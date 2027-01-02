/*
 * The device-test on a system that is not a phone: the pages can be looked at, and what only a phone has says so. See device.h. A Mac
 * has some of it (device_macos.m, device_apple.m), and takes the rest from here.
 * SPDX-License-Identifier: MIT
 */
#include "device.h"
#include "device_desk.h"

#include <string.h>

LnvResult dt_device_pace_begin(const LnvPlatformWindow *window, uint32_t drawables)
{
    LNV_UNUSED(window);
    LNV_UNUSED(drawables);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_pace(const LnvPlatformWindow *window, DtPace *out)
{
    LNV_UNUSED(window);
    memset(out, 0, sizeof(*out));
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_turn(const LnvPlatformWindow *window, bool landscape)
{
    LNV_UNUSED(window);
    LNV_UNUSED(landscape);
    return LNV_ERR_UNSUPPORTED;
}

bool dt_device_turn_refused(void) { return false; }

LnvResult dt_device_touch(const LnvPlatformWindow *window, uint32_t what, const LnvVec2 *at, uint32_t count)
{
    LNV_UNUSED(window);
    LNV_UNUSED(what);
    LNV_UNUSED(at);
    LNV_UNUSED(count);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_type(DtTypeWhat what, const char *text, LnvVec2 at)
{
    LNV_UNUSED(what);
    LNV_UNUSED(text);
    LNV_UNUSED(at);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_typed(LnvStrBuf *out)
{
    LNV_UNUSED(out);
    return LNV_ERR_UNSUPPORTED;
}

bool dt_device_takes_locale(void) { return false; }
bool dt_device_keeps_typed(void) { return false; }

LnvResult dt_device_typed_selection(uint32_t *from, uint32_t *to)
{
    *from = *to = 0u;
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_typed_marked(uint32_t *from, uint32_t *to)
{
    *from = *to = 0u;
    return LNV_ERR_UNSUPPORTED;
}

bool dt_device_later(void (*fn)(void *user), void *user)
{
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    return false;
}

LnvResult dt_device_hear(const LnvPlatformWindow *window, uint32_t what, const char *name, uint32_t *out_places, uint32_t *out_nameless)
{
    LNV_UNUSED(window);
    LNV_UNUSED(what);
    LNV_UNUSED(name);
    if (out_places != NULL) *out_places = 0u;
    if (out_nameless != NULL) *out_nameless = 0u;
    return LNV_ERR_UNSUPPORTED;
}

bool dt_plain_main(int argc, char **argv)
{
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    return false;
}

bool dt_device_after(uint32_t ms, void (*fn)(void *user), void *user)
{
    LNV_UNUSED(ms);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    return false;
}

void dt_device_words(const LnvPlatformWindow *window, const char *text)
{
    LNV_UNUSED(window);
    LNV_UNUSED(text);
}

LnvResult dt_device_plain_begin(const LnvPlatformWindow *window)
{
    LNV_UNUSED(window);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_plain_set(const char *text)
{
    LNV_UNUSED(text);
    return LNV_ERR_UNSUPPORTED;
}

void dt_device_plain_end(void) {}

LnvResult dt_device_open_with(const char *path)
{
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

const char *dt_device_slow_file(uint32_t *out_size)
{
    *out_size = 0u;
    return NULL;
}

void dt_device_pick_next(const char *path) { LNV_UNUSED(path); }

bool dt_device_picking(const LnvPlatformWindow *window)
{
    LNV_UNUSED(window);
    return false;
}

LnvResult dt_device_pick(const LnvPlatformWindow *window, const char *path)
{
    LNV_UNUSED(window);
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_sound(uint32_t what)
{
    LNV_UNUSED(what);
    return LNV_ERR_UNSUPPORTED;
}

#if !defined(LNV_PLATFORM_MACOS)
void dt_device_read(DtDevice *out) { memset(out, 0, sizeof(*out)); }

/* Where the program was started: there is no folder that belongs to it. */
LnvResult dt_device_documents(LnvStrBuf *out) { return lnv_strbuf_append_cstr(out, "."); }

LnvResult dt_device_share(const LnvPlatformWindow *window, const char *path)
{
    LNV_UNUSED(window);
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

void dt_device_catch_crashes(const char *path) { LNV_UNUSED(path); }

bool dt_device_listens(void)
{
    return false;
}

LnvResult dt_device_film(const char *path)
{
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_film_hdr(const char *path)
{
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_playing(LnvStrBuf *out_title, bool *moves)
{
    LNV_UNUSED(out_title);
    *moves = false;
    return LNV_ERR_UNSUPPORTED;
}

/* ==== What device_desk.h wants ================================================================ */

bool dt_desk_is_one(void) { return false; }

LnvResult dt_desk_clip_keep(bool *out_empty)
{
    *out_empty = false;
    return LNV_ERR_UNSUPPORTED;
}

int64_t dt_desk_clip_count(void) { return 0; }
LnvResult dt_desk_clip_back(void) { return LNV_OK; }

void dt_desk_watch(void (*fn)(void *user, uint32_t what), void *user)
{
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
}

LnvResult dt_desk_numbers(const LnvPlatformWindow *window, bool on)
{
    LNV_UNUSED(window);
    LNV_UNUSED(on);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_desk_drop_layer(const LnvPlatformWindow *window, bool on)
{
    LNV_UNUSED(window);
    LNV_UNUSED(on);
    return LNV_ERR_UNSUPPORTED;
}

void dt_desk_waits(void (*tell)(void *user, const char *line), void *user)
{
    LNV_UNUSED(tell);
    LNV_UNUSED(user);
}

void dt_desk_resize_watch(const LnvPlatformWindow *window, void (*fn)(void *user, bool ended, const DtDeskResizeHw *hw), void *user)
{
    LNV_UNUSED(window);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
}

void dt_desk_names(void (*tell)(void *user, const char *name), void *user)
{
    LNV_UNUSED(tell);
    LNV_UNUSED(user);
}
#endif
