/*
 * A test host for widgets, see host.h.
 * SPDX-License-Identifier: MIT
 */
#include "host.h"

#include "lunivect/core/files.h"
#include "lunivect/core/time.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define WHEEL_UNIT_DIP 48.0f
#define SETTLE_FRAMES 625u /* 10 s */

struct Host {
    LnvContext *ctx;
    LnvGpuDevice *gpu;
    LnvRender2D *render;
    LnvTextEngine *text;
    LnvUi *ui;
    LnvUiHostServices services;
    LnvGpuTexture target;
    LnvGpuBuffer readback;
    uint32_t width, height, pixel_width, pixel_height;
    uint32_t row_pitch;
    float scale;
    int64_t now;
    double cpu_ms;
    float wheel_unit;
    uint32_t mouse_buttons, mouse_clicks;
    LnvKey held[8];      /* 0: none */
    char *clipboard;
    LnvSystemCursor cursor;
    bool text_input;
    LnvRect caret;
    LnvTrackingAllocator memory;
};

/* ---- errors ---- */

static void fail(const char *what, const char *why, const char *more)
{
    fprintf(stderr, "test host: %s: %s%s%s\n", what, why, more != NULL && more[0] != '\0' ? ": " : "", more != NULL ? more : "");
    exit(2);
}

void host_check(Host *h, LnvResult r, const char *what)
{
    if (r != LNV_OK) fail(what, lnv_result_name(r), h != NULL && h->ctx != NULL ? lnv_context_last_error(h->ctx) : NULL);
}

/* `what` is the call itself */
#define CHECK(h, call) host_check((h), (call), #call)

static void *allocate(size_t size)
{
    void *p = calloc(1, size > 0u ? size : 1u);
    if (p == NULL) fail("allocate", "no memory", NULL);
    return p;
}

static char *copy_text(const char *text)
{
    const size_t size = strlen(text) + 1u;
    char *copy = (char *)allocate(size);
    memcpy(copy, text, size);
    return copy;
}

/* ---- what the UI asks of its window ---- */

static LnvResult on_set_clipboard(void *user, const char *utf8)
{
    host_set_clipboard((Host *)user, utf8);
    return LNV_OK;
}

static LnvResult on_get_clipboard(void *user, LnvStrBuf *out)
{
    return lnv_strbuf_append_cstr(out, host_clipboard((const Host *)user));
}

static LnvResult on_set_cursor(void *user, LnvSystemCursor cursor)
{
    ((Host *)user)->cursor = cursor;
    return LNV_OK;
}

static LnvResult on_text_input(void *user, bool enabled, LnvRect caret)
{
    Host *h = (Host *)user;
    h->text_input = enabled;
    h->caret = caret;
    return LNV_OK;
}

static void on_request_frame(void *user) { LNV_UNUSED(user); } /* host_wants_frame asks */

/* ---- open and close ---- */

static LnvTheme *new_theme(Host *h, LnvBuiltinTheme which)
{
    LnvTheme *theme = NULL;
    CHECK(h, lnv_theme_create_builtin(h->ctx, which, NULL, &theme));
    return theme;
}

static Host *open_host(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme which, bool card)
{
    Host *h = (Host *)allocate(sizeof(Host));
    LnvContextDesc context = lnv_context_desc_default();
    LnvGpuDeviceDesc gpu_desc = lnv_gpu_device_desc_default();
    LnvUiDesc ui_desc = lnv_ui_desc_default();
    LnvGpuTextureDesc texture;
    LnvGpuBufferDesc buffer;
    LnvTheme *theme;

    h->width = width;
    h->height = height;
    h->scale = scale;
    h->pixel_width = (uint32_t)lroundf((float)width * scale);
    h->pixel_height = (uint32_t)lroundf((float)height * scale);
    h->now = LNV_NS_PER_SEC; /* 0 means "no time" in some places */
    h->wheel_unit = WHEEL_UNIT_DIP;
    lnv_tracking_allocator_init(&h->memory, NULL);
    context.allocator = &h->memory.iface;
    CHECK(h, lnv_context_create(&context, &h->ctx));
#if !defined(__APPLE__)
    if (!card) gpu_desc.flags = LNV_GPU_DEVICE_SOFTWARE;
#else
    LNV_UNUSED(card);
#endif
    CHECK(h, lnv_gpu_device_create(h->ctx, &gpu_desc, &h->gpu));
    CHECK(h, lnv_text_engine_create(h->ctx, NULL, &h->text));
    CHECK(h, lnv_render2d_create(h->gpu, NULL, &h->render));

    memset(&texture, 0, sizeof(texture));
    texture.size = (uint32_t)sizeof(texture);
    texture.width = h->pixel_width;
    texture.height = h->pixel_height;
    texture.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    texture.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    CHECK(h, lnv_gpu_texture_create(h->gpu, &texture, NULL, &h->target));
    h->row_pitch = (h->pixel_width * 4u + LNV_GPU_COPY_PITCH_ALIGNMENT - 1u) & ~(LNV_GPU_COPY_PITCH_ALIGNMENT - 1u);
    memset(&buffer, 0, sizeof(buffer));
    buffer.size = (uint32_t)sizeof(buffer);
    buffer.byte_size = (uint64_t)h->row_pitch * h->pixel_height;
    buffer.usage = LNV_GPU_BUFFER_COPY_DST;
    buffer.memory = LNV_GPU_MEMORY_READBACK;
    CHECK(h, lnv_gpu_buffer_create(h->gpu, &buffer, NULL, &h->readback));

    h->services.size = (uint32_t)sizeof(h->services);
    h->services.user = h;
    h->services.set_clipboard_text = on_set_clipboard;
    h->services.get_clipboard_text = on_get_clipboard;
    h->services.set_cursor = on_set_cursor;
    h->services.set_text_input = on_text_input;
    h->services.request_frame = on_request_frame;
    theme = new_theme(h, which);
    ui_desc.render2d = h->render;
    ui_desc.text = h->text;
    ui_desc.theme = theme;
    ui_desc.host = &h->services;
    CHECK(h, lnv_ui_create(h->ctx, &ui_desc, &h->ui));
    lnv_theme_release(theme);
    return h;
}

static Host *with_widgets(Host *h)
{
    CHECK(h, lnv_ui_register_builtin_widgets(h->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                        LNV_WIDGETS_PRO));
    return h;
}

Host *host_open(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme)
{
    return with_widgets(open_host(width, height, scale, theme, false));
}

Host *host_open_gpu(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme)
{
    return with_widgets(open_host(width, height, scale, theme, true));
}

Host *host_open_bare(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme)
{
    return open_host(width, height, scale, theme, false);
}

void host_close(Host *h)
{
    uint64_t left;
    LnvAllocStats memory;
    lnv_ui_destroy(h->ui);
    lnv_gpu_buffer_destroy(h->gpu, h->readback);
    lnv_gpu_texture_destroy(h->gpu, h->target);
    lnv_render2d_destroy(h->render);
    lnv_text_engine_destroy(h->text);
    lnv_gpu_device_destroy(h->gpu);
    left = lnv_context_live_objects(h->ctx);
    if (left != 0u) {
        fprintf(stderr, "test host: %llu objects of Lunivect have not been released\n", (unsigned long long)left);
        exit(2);
    }
    lnv_context_destroy(h->ctx);
    lnv_tracking_allocator_stats(&h->memory, &memory);
    if (memory.live_count != 0u) {
        fprintf(stderr, "test host: %llu blocks of memory with %llu bytes have not been freed\n", (unsigned long long)memory.live_count,
                (unsigned long long)memory.live_bytes);
        exit(2);
    }
    lnv_tracking_allocator_destroy(&h->memory);
    free(h->clipboard);
    free(h);
}

LnvUi *host_ui(Host *h) { return h->ui; }

void host_set_theme(Host *h, LnvBuiltinTheme which)
{
    LnvTheme *theme = new_theme(h, which);
    CHECK(h, lnv_ui_set_theme(h->ui, theme));
    lnv_theme_release(theme);
}

/* ---- time and frames ---- */

void host_frame(Host *h, uint32_t ms)
{
    LnvUiFrameInfo info = lnv_ui_frame_info_default();
    LnvRender2DTarget target;
    LnvCanvas *canvas = NULL;
    LnvResult drawn;
    int64_t start;

    h->now += (int64_t)ms * LNV_NS_PER_MS;
    info.time_ns = h->now;
    info.width = (float)h->width;
    info.height = (float)h->height;
    info.content_scale = h->scale;
    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = h->target;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    target.content_scale = h->scale;
    target.time_ns = h->now;

    CHECK(h, lnv_gpu_begin_frame(h->gpu, NULL));
    start = lnv_time_now_ns();
    CHECK(h, lnv_ui_begin_frame(h->ui, &info));
    CHECK(h, lnv_ui_update(h->ui));
    CHECK(h, lnv_render2d_begin(h->render, &target, &canvas));
    drawn = lnv_ui_draw(h->ui, canvas);
    host_check(h, drawn, "lnv_ui_draw");                 /* also the first thing that went wrong on the canvas: an application would go on */
    CHECK(h, lnv_render2d_end(h->render, canvas, NULL));
    h->cpu_ms = (double)(lnv_time_now_ns() - start) / (double)LNV_NS_PER_MS;
    CHECK(h, lnv_gpu_end_frame(h->gpu));
}

bool host_wants_frame(const Host *h)
{
    int64_t at = INT64_MAX;
    return lnv_ui_needs_frame(h->ui, &at) || at <= h->now;
}

int64_t host_next_timer_ms(const Host *h)
{
    int64_t at = INT64_MAX;
    if (lnv_ui_needs_frame(h->ui, &at)) return 0;
    return at == INT64_MAX ? -1 : at <= h->now ? 0 : (at - h->now) / LNV_NS_PER_MS;
}

uint32_t host_settle(Host *h)
{
    uint32_t frames = 0u;
    while (host_wants_frame(h)) {
        if (++frames > SETTLE_FRAMES) {
            fail("host_settle", "the UI has wanted another frame for 10 s", "does `draw` or a timer ask for the next one each time?");
        }
        host_frame(h, 16u);
    }
    return frames;
}

int64_t host_now(const Host *h) { return h->now; }
double host_last_frame_ms(const Host *h) { return h->cpu_ms; }

/* ---- input ---- */

static void push(Host *h, LnvEvent *event, LnvEventType type)
{
    event->type = type;
    event->timestamp_ns = h->now;
    CHECK(h, lnv_ui_push_event(h->ui, event));
}

/* A keyboard has no LNV_MOD_PRIMARY: a widget that forgets lnv_key_mods_normalize shall fail here as well. */
static LnvKeyMods as_pressed(LnvKeyMods mods)
{
#if defined(__APPLE__)
    const LnvKeyMods primary = LNV_MOD_SUPER;
#else
    const LnvKeyMods primary = LNV_MOD_CTRL;
#endif
    return (mods & LNV_MOD_PRIMARY) != 0u ? (mods & ~LNV_MOD_PRIMARY) | primary : mods;
}

static void mouse(Host *h, LnvEventType type, LnvPointerButton button, float x, float y, uint32_t clicks, LnvKeyMods mods)
{
    LnvEvent event;
    memset(&event, 0, sizeof(event));
    if (type == LNV_EVENT_POINTER_DOWN) {
        h->mouse_buttons |= LNV_BUTTON_MASK(button);
        h->mouse_clicks = clicks;
    }
    if (type == LNV_EVENT_POINTER_UP) {
        h->mouse_buttons &= ~LNV_BUTTON_MASK(button);
        clicks = h->mouse_clicks; /* as the systems do it: DOUBLE_CLICK comes when the button goes up */
    }
    event.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    event.u.pointer.x = x;
    event.u.pointer.y = y;
    event.u.pointer.button = button;
    event.u.pointer.buttons = h->mouse_buttons;
    event.u.pointer.clicks = clicks;
    event.u.pointer.pressure = h->mouse_buttons != 0u ? 1.0f : 0.0f;
    event.u.pointer.mods = as_pressed(mods);
    push(h, &event, type);
}

void host_mouse_move(Host *h, float x, float y) { host_mouse_move_with(h, x, y, 0u); }

void host_mouse_move_with(Host *h, float x, float y, LnvKeyMods mods)
{
    mouse(h, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_NONE, x, y, 0u, mods);
}

void host_button(Host *h, LnvPointerButton button, bool down, float x, float y, uint32_t clicks, LnvKeyMods mods)
{
    mouse(h, down ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP, button, x, y, clicks, mods);
}

void host_mouse_down(Host *h, float x, float y, uint32_t clicks, LnvKeyMods mods)
{
    mouse(h, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, x, y, clicks, mods);
}

void host_mouse_up(Host *h, float x, float y) { mouse(h, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, x, y, 1u, 0u); }

void host_click(Host *h, float x, float y, LnvKeyMods mods)
{
    host_mouse_move(h, x, y);
    host_mouse_down(h, x, y, 1u, mods);
    host_mouse_up(h, x, y);
}

void host_right_click(Host *h, float x, float y, LnvKeyMods mods)
{
    host_mouse_move(h, x, y);
    mouse(h, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_RIGHT, x, y, 1u, mods);
    mouse(h, LNV_EVENT_POINTER_UP, LNV_BUTTON_RIGHT, x, y, 1u, mods);
}

static void wheel(Host *h, float x, float y, float dx, float dy, float unit, LnvWheelFlags flags, LnvKeyMods mods)
{
    LnvEvent event;
    memset(&event, 0, sizeof(event));
    event.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    event.u.pointer.x = x;
    event.u.pointer.y = y;
    event.u.pointer.buttons = h->mouse_buttons;
    event.u.pointer.wheel_x = dx;
    event.u.pointer.wheel_y = dy;
    event.u.pointer.wheel_unit_dip = unit;
    event.u.pointer.wheel_flags = flags;
    event.u.pointer.mods = as_pressed(mods);
    push(h, &event, LNV_EVENT_POINTER_WHEEL);
}

void host_set_wheel_unit(Host *h, float dip) { h->wheel_unit = dip; }

void host_wheel(Host *h, float x, float y, float notches, LnvKeyMods mods)
{
    wheel(h, x, y, 0.0f, notches, h->wheel_unit, 0u, mods);
}

/* Positive wheel_x scrolls to the right, that is, the content goes to the left. */
void host_touchpad(Host *h, float x, float y, float dx, float dy) { wheel(h, x, y, -dx, dy, 1.0f, LNV_WHEEL_PRECISE, 0u); }

void host_pinch(Host *h, LnvGesturePhase phase, float x, float y, float scale)
{
    LnvEvent event;
    memset(&event, 0, sizeof(event));
    event.u.gesture.phase = phase;
    event.u.gesture.finger_count = 2u;
    event.u.gesture.center_x = x;
    event.u.gesture.center_y = y;
    event.u.gesture.scale = scale;
    push(h, &event, LNV_EVENT_GESTURE_PINCH);
}

static void touch(Host *h, LnvEventType type, uint32_t finger, float x, float y)
{
    LnvEvent event;
    const bool down = type == LNV_EVENT_POINTER_DOWN || type == LNV_EVENT_POINTER_MOVE;
    memset(&event, 0, sizeof(event));
    event.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    event.u.pointer.pointer_id = (uint64_t)finger + 1u; /* 0 is the mouse */
    event.u.pointer.x = x;
    event.u.pointer.y = y;
    event.u.pointer.button = type != LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_LEFT : LNV_BUTTON_NONE;
    event.u.pointer.buttons = down ? LNV_BUTTON_MASK(LNV_BUTTON_LEFT) : 0u;
    event.u.pointer.clicks = type != LNV_EVENT_POINTER_MOVE ? 1u : 0u;
    event.u.pointer.pressure = down ? 1.0f : 0.0f;
    push(h, &event, type);
}

void host_touch_down(Host *h, uint32_t finger, float x, float y) { touch(h, LNV_EVENT_POINTER_DOWN, finger, x, y); }
void host_touch_move(Host *h, uint32_t finger, float x, float y) { touch(h, LNV_EVENT_POINTER_MOVE, finger, x, y); }
void host_touch_up(Host *h, uint32_t finger, float x, float y) { touch(h, LNV_EVENT_POINTER_UP, finger, x, y); }
void host_touch_cancel(Host *h, uint32_t finger, float x, float y) { touch(h, LNV_EVENT_POINTER_CANCEL, finger, x, y); }

static void press_key(Host *h, LnvEventType type, LnvKey key, uint32_t scancode, bool repeat, LnvKeyMods mods)
{
    LnvEvent event;
    memset(&event, 0, sizeof(event));
    event.u.key.key = key;
    event.u.key.scancode = scancode;
    event.u.key.repeat = repeat;
    event.u.key.mods = as_pressed(mods);
    push(h, &event, type);
}

void host_key(Host *h, LnvKey key, LnvKeyMods mods) { host_key_at(h, key, 0u, mods); }

void host_key_at(Host *h, LnvKey key, uint32_t scancode, LnvKeyMods mods)
{
    press_key(h, LNV_EVENT_KEY_DOWN, key, scancode, false, mods);
    press_key(h, LNV_EVENT_KEY_UP, key, scancode, false, mods);
}

/* Where `key` is among those that are held, or where 0 is: the first free place. */
static uint32_t find_held(const Host *h, LnvKey key)
{
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(h->held) && h->held[i] != key; ++i) {
    }
    return i;
}

void host_key_down(Host *h, LnvKey key, LnvKeyMods mods)
{
    const bool repeat = find_held(h, key) < LNV_ARRAY_COUNT(h->held);
    if (!repeat) {
        const uint32_t place = find_held(h, 0u);
        if (place == LNV_ARRAY_COUNT(h->held)) fail("host_key_down", "more than 8 keys are held", NULL);
        h->held[place] = key;
    }
    press_key(h, LNV_EVENT_KEY_DOWN, key, 0u, repeat, mods);
}

void host_key_up(Host *h, LnvKey key, LnvKeyMods mods)
{
    const uint32_t place = find_held(h, key);
    if (place < LNV_ARRAY_COUNT(h->held)) h->held[place] = 0u;
    press_key(h, LNV_EVENT_KEY_UP, key, 0u, false, mods);
}

void host_type(Host *h, const char *utf8)
{
    LnvEvent event;
    memset(&event, 0, sizeof(event));
    event.u.text.text = utf8;
    push(h, &event, LNV_EVENT_TEXT_INPUT);
}

void host_window_focus(Host *h, bool has_focus)
{
    LnvEvent event;
    memset(&event, 0, sizeof(event));
    if (!has_focus) { /* that they are let go is heard by the other window */
        h->mouse_buttons = 0u;
        memset(h->held, 0, sizeof(h->held));
    }
    push(h, &event, has_focus ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST);
}

/* ---- what the UI wants from its window ---- */

const char *host_clipboard(const Host *h) { return h->clipboard != NULL ? h->clipboard : ""; }

void host_set_clipboard(Host *h, const char *utf8)
{
    char *copy = copy_text(utf8);
    free(h->clipboard);
    h->clipboard = copy;
}

LnvSystemCursor host_cursor(const Host *h) { return h->cursor; }

bool host_text_input(const Host *h, LnvRect *out_caret)
{
    if (out_caret != NULL) *out_caret = h->caret;
    return h->text_input;
}

/* ---- pictures ---- */

HostPicture host_picture(Host *h)
{
    const size_t line = (size_t)h->pixel_width * 4u, size = (size_t)h->row_pitch * h->pixel_height;
    uint8_t *padded = (uint8_t *)allocate(size);
    LnvGpuCommandBuffer *commands = NULL;
    LnvGpuTextureRegion region;
    HostPicture p;
    uint32_t y;

    memset(&region, 0, sizeof(region));
    region.width = h->pixel_width;
    region.height = h->pixel_height;
    CHECK(h, lnv_gpu_begin_frame(h->gpu, NULL));
    CHECK(h, lnv_gpu_acquire_command_buffer(h->gpu, &commands));
    lnv_gpu_cmd_copy_texture_to_buffer(commands, h->target, &region, h->readback, 0u, h->row_pitch);
    CHECK(h, lnv_gpu_submit(h->gpu, commands));
    CHECK(h, lnv_gpu_end_frame(h->gpu));
    CHECK(h, lnv_gpu_wait_idle(h->gpu));
    CHECK(h, lnv_gpu_buffer_read(h->gpu, h->readback, 0u, padded, (uint64_t)size));

    p.width = h->pixel_width;
    p.height = h->pixel_height;
    p.pixels = (uint8_t *)allocate(line * h->pixel_height);
    for (y = 0u; y < p.height; ++y) memcpy(p.pixels + y * line, padded + (size_t)y * h->row_pitch, line);
    free(padded);
    return p;
}

void host_picture_free(HostPicture *p)
{
    free(p->pixels);
    memset(p, 0, sizeof(*p));
}

LnvColor8 host_picture_at(const HostPicture *p, uint32_t x, uint32_t y)
{
    const uint8_t *c;
    if (x >= p->width || y >= p->height) fail("host_picture_at", "outside of the picture", NULL);
    c = p->pixels + ((size_t)y * p->width + x) * 4u;
    return lnv_color8(c[0], c[1], c[2], c[3]);
}

uint32_t host_picture_diff(const HostPicture *a, const HostPicture *b, uint32_t tolerance, LnvRect *out_box)
{
    uint32_t x, y, i, count = 0u, x0 = UINT32_MAX, y0 = 0u, x1 = 0u, y1 = 0u;
    if (out_box != NULL) *out_box = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (a->width != b->width || a->height != b->height) return UINT32_MAX;
    for (y = 0u; y < a->height; ++y) {
        for (x = 0u; x < a->width; ++x) {
            const uint8_t *pa = a->pixels + ((size_t)y * a->width + x) * 4u, *pb = b->pixels + ((size_t)y * a->width + x) * 4u;
            bool differs = false;
            for (i = 0u; i < 4u; ++i) differs = differs || (uint32_t)abs((int)pa[i] - (int)pb[i]) > tolerance;
            if (!differs) continue;
            if (count++ == 0u) y0 = y;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            y1 = y;
        }
    }
    if (count > 0u && out_box != NULL) *out_box = lnv_rect((float)x0, (float)y0, (float)(x1 - x0 + 1u), (float)(y1 - y0 + 1u));
    return count;
}

/* PNG without compression: a line of the picture is one stored block of the zlib stream. */
static uint32_t crc32_of(uint32_t crc, const uint8_t *data, size_t size)
{
    size_t i;
    int bit;
    for (i = 0u; i < size; ++i) {
        crc ^= data[i];
        for (bit = 0; bit < 8; ++bit) crc = (crc & 1u) != 0u ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
    }
    return crc;
}

static uint8_t *put_be32(uint8_t *out, uint32_t v)
{
    out[0] = (uint8_t)(v >> 24);
    out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8);
    out[3] = (uint8_t)v;
    return out + 4;
}

/* `begin` is where the length goes, 4 bytes before the name; `end` is behind the data. */
static uint8_t *end_chunk(uint8_t *begin, uint8_t *end)
{
    (void)put_be32(begin, (uint32_t)(end - begin - 8));
    return put_be32(end, crc32_of(0xFFFFFFFFu, begin + 4, (size_t)(end - begin - 4)) ^ 0xFFFFFFFFu);
}

static uint8_t *begin_chunk(uint8_t *begin, const char *name)
{
    memcpy(begin + 4, name, 4u);
    return begin + 8;
}

void host_picture_save(Host *h, const HostPicture *p, const char *path)
{
    static const uint8_t signature[8] = {0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n'};
    static const uint8_t rgba8[5] = {8u, 6u, 0u, 0u, 0u};
    const size_t line = (size_t)p->width * 4u + 1u; /* one byte for the filter */
    uint8_t *file, *out, *begin;
    uint32_t y, a = 1u, b = 0u;
    size_t i;

    if (p->width == 0u || p->height == 0u || line > 65535u) fail("host_picture_save", "empty, or wider than 16383 pixels", path);
    file = (uint8_t *)allocate((line + 5u) * p->height + 128u);
    memcpy(file, signature, sizeof(signature));
    begin = file + sizeof(signature);
    out = begin_chunk(begin, "IHDR");
    out = put_be32(put_be32(out, p->width), p->height);
    memcpy(out, rgba8, sizeof(rgba8));
    begin = end_chunk(begin, out + sizeof(rgba8));
    out = begin_chunk(begin, "IDAT");
    *out++ = 0x78u;
    *out++ = 0x01u;
    for (y = 0u; y < p->height; ++y) {
        *out++ = y + 1u == p->height ? 1u : 0u;
        *out++ = (uint8_t)(line & 0xFFu);
        *out++ = (uint8_t)(line >> 8);
        *out++ = (uint8_t)(~line & 0xFFu);
        *out++ = (uint8_t)((~line >> 8) & 0xFFu);
        out[0] = 0u;
        memcpy(out + 1, p->pixels + y * (line - 1u), line - 1u);
        for (i = 0u; i < line; ++i) {
            a = (a + out[i]) % 65521u;
            b = (b + a) % 65521u;
        }
        out += line;
    }
    begin = end_chunk(begin, put_be32(out, b << 16 | a));
    begin = end_chunk(begin, begin_chunk(begin, "IEND"));
    host_check(h, lnv_fs_write_all(path, file, (size_t)(begin - file), LNV_FS_REPLACE), path);
    free(file);
}

/* ---- screen readers ---- */

static void print_semantics(Host *h, LnvSemanticId id, uint32_t depth, FILE *out)
{
    static const char *const roles[] = {
        "generic", "group", "window", "text", "image", "button", "checkbox", "radio", "switch", "slider", "progress", "text field",
        "scroll view", "tooltip", "link", "list", "canvas", "list item", "splitter", "menu", "menu item", "separator", "dialog",
        "tab list", "tab", "tab panel", "text area", "combo box", "toast", "tree", "tree item", "table", "table row", "table cell",
        "table header", "dock space", "graph", "spin button", "menu bar", "tool bar", "status bar"};
    static const char *const states[] = {"checked", "mixed", "expanded", "disabled", "read-only", "required", "invalid", "selected",
                                         "focused", "focusable", "hidden"};
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId *children;
    uint32_t i, count;

    CHECK(h, lnv_ui_semantic_info(h->ui, id, &info));
    fprintf(out, "%*s%s", (int)(depth * 2u), "", info.base.role < LNV_ARRAY_COUNT(roles) ? roles[info.base.role] : "?");
    if (info.base.name != NULL && info.base.name[0] != '\0') fprintf(out, " \"%s\"", info.base.name);
    if (info.base.value_text != NULL && info.base.value_text[0] != '\0') fprintf(out, " = \"%s\"", info.base.value_text);
    for (i = 0u; i < LNV_ARRAY_COUNT(states); ++i) if ((info.base.states & (1u << i)) != 0u) fprintf(out, " %s", states[i]);
    if (info.row_index != 0u) fprintf(out, " row %u", (unsigned)info.row_index);
    if (info.col_index != 0u) fprintf(out, " column %u", (unsigned)info.col_index);
    if (info.pos_in_set != 0u) fprintf(out, " %u of %u", (unsigned)info.pos_in_set, (unsigned)info.set_size);
    fprintf(out, " (%g, %g, %g x %g)%s\n", (double)info.bounds_dip.x, (double)info.bounds_dip.y, (double)info.bounds_dip.w,
            (double)info.bounds_dip.h, lnv_semantic_id_equal(id, lnv_ui_semantic_focused(h->ui)) ? " <- focus" : "");
    count = lnv_ui_semantic_children_ex(h->ui, id, NULL, 0u);
    children = (LnvSemanticId *)allocate(count * sizeof(LnvSemanticId));
    if (lnv_ui_semantic_children_ex(h->ui, id, children, count) != count) {
        fail("host_print_semantics", "the number of children is another one when they are asked for", NULL);
    }
    for (i = 0u; i < count; ++i) print_semantics(h, children[i], depth + 1u, out);
    free(children);
}

void host_print_semantics(Host *h, LnvNode node, FILE *out) { print_semantics(h, lnv_semantic_id_node(node), 0u, out); }
