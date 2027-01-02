/*
 * Lunivect soak test (T7-COMPAT-01): the same work again and again for minutes or hours, and whether anything grows or gets slower.
 * SPDX-License-Identifier: MIT
 *
 *   lnv_soak [--minutes 3] [--only list,text] [--software] [--own-desktop] [--leak memory|handle|window|device] [--test-judge]
 *
 * It opens windows: on a computer that somebody is working with only with --own-desktop (Windows), where nobody sees them. No sound is made: the
 * audio is mixed by the engine without a device. It is not one of the default tests: .github/workflows/weekly.yml runs it for a few minutes,
 * and a long run (--minutes 60 and more) is started by hand.
 *
 * A round is one turn of each load, a few seconds for each:
 *   windows   a second window with controls is opened and closed again, and a dialog in the first one
 *   theme     light and dark with another accent each time
 *   list      2 000 rows are scrolled, and rows are added and removed above and below
 *   text      typing into a field and an area, in several scripts, with undo; the letters go on to new ones, so that the atlas fills
 *   images    pictures are decoded at other sizes on other threads, shown and thrown away
 *   audio     four streams are mixed, and jump
 *   lost      the GPU device is lost and comes back
 *   resize    the window changes its size
 * The device is lost only in the last third of the rounds: a new one gives back what the driver has kept for the old one, and would hide that it
 * grows. The two parts are judged for themselves, and both have to pass.
 * In a run of less than ten minutes every round does exactly the same, so nothing at all may grow once the caches are full. In a longer one
 * the text is always new, and the caches throw the oldest away.
 * After a round all of it is gone again, and what is left is written down: see SoakWhat in soak.h. soak_judge.c has what counts as growing and how
 * the limits were found. The result is 0 only if nothing grows; every number of every round is in soak.csv.
 */
#include "soak.h"

#include "lunivect/app.h"
#include "lunivect/audio.h"
#include "lunivect/core/files.h"
#include "lunivect/image_provider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SOAK_ROWS = 2000, SOAK_ROWS_MOST = 4000, SOAK_PICTURES = 6, SOAK_STREAMS = 4, SOAK_ROUNDS_MOST = 240, SOAK_FRAMES_KEPT = 10000 };

typedef struct SoakRows {
    LnvListModel base;
    uint64_t keys[SOAK_ROWS_MOST];
    uint32_t count;
    uint64_t next_key;
    LnvListModelChangedFn changed;
    void *changed_user;
} SoakRows;

typedef struct Soak {
    LnvContext *ctx;
    LnvAllocator touched; /* under `heap` */
    LnvTrackingAllocator heap;
    LnvApp *app;
    LnvWindow *window;
    LnvUi *ui;
    LnvNode column, list, field, area, pictures[SOAK_PICTURES], dialog;
    SoakRows rows;
    LnvRender2DImage images[SOAK_PICTURES];
    LnvImageProvider *provider;
    LnvFileSystem *files;
    LnvAudioEngine *engine;
    LnvAudioOutput *out;
    LnvAudioStream streams[SOAK_STREAMS];
    float pcm[2 * 960];
    LnvWindow *second;
    uint32_t random;
    uint32_t letter;
    bool varied;            /* something new in each round; otherwise every round does exactly the same */
    uint64_t losses, shown;
    const char *failed;         /* the first thing that went wrong */
    LnvResult why;
} Soak;

/* The heap of a program that has used all of its memory once: large blocks are written when they are taken. A system gives a page to a process when it
 * is written for the first time, so a ring that fills up over minutes looks just like a leak of the process (KI-2316). */
enum { SOAK_LARGE = 16384 };

static void *touched_alloc(void *user, size_t size, size_t align)
{
    void *const p = lnv_alloc((const LnvAllocator *)user, size, align);
    if (p != NULL && size >= (size_t)SOAK_LARGE) memset(p, 0xA5, size);
    return p;
}

static void *touched_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    unsigned char *const p = (unsigned char *)lnv_realloc((const LnvAllocator *)user, ptr, old_size, new_size, align);
    if (p != NULL && new_size >= (size_t)SOAK_LARGE && new_size > old_size) memset(p + old_size, 0xA5, new_size - old_size);
    return p;
}

static void touched_free(void *user, void *ptr, size_t size, size_t align) { lnv_free((const LnvAllocator *)user, ptr, size, align); }

/* The frames of a round, as the app tells them. Written once before anything is measured, for the same reason. */
static LnvFrameStats g_stats[SOAK_FRAMES_KEPT];
static double g_frame_us[SOAK_FRAMES_KEPT];

static uint32_t soak_random(Soak *s, uint32_t below)
{
    s->random = s->random * 1664525u + 1013904223u;
    return (s->random >> 8) % below;
}

static void soak_must(Soak *s, LnvResult r, const char *what)
{
    if (r == LNV_OK || s->failed != NULL) return;
    s->failed = what;
    s->why = r;
}

/* ---- the rows ----------------------------------------------------------------------- */

static uint32_t rows_count(const LnvListModel *m) { return ((const SoakRows *)(const void *)m)->count; }
static uint64_t rows_key(const LnvListModel *m, uint32_t i) { return ((const SoakRows *)(const void *)m)->keys[i]; }

static uint32_t rows_index(const LnvListModel *m, uint64_t key)
{
    const SoakRows *r = (const SoakRows *)(const void *)m;
    uint32_t i;
    for (i = 0u; i < r->count; ++i) {
        if (r->keys[i] == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult rows_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    SoakRows *r = (SoakRows *)(void *)m;
    r->changed = fn;
    r->changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void rows_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((SoakRows *)(void *)m)->changed = NULL;
}

static const LnvListModelVtbl g_rows = { (uint32_t)sizeof(LnvListModelVtbl), rows_count, rows_key, NULL, rows_index, rows_subscribe, rows_unsubscribe };

static void rows_change(SoakRows *r, LnvListChangeKind kind, uint32_t index, uint32_t count)
{
    LnvListChange c;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.index = index;
    c.count = count;
    if (r->changed != NULL) r->changed(r->changed_user, &c);
}

static void rows_insert(SoakRows *r, uint32_t index, uint32_t count)
{
    uint32_t i;
    memmove(&r->keys[index + count], &r->keys[index], (r->count - index) * sizeof(r->keys[0]));
    for (i = 0u; i < count; ++i) r->keys[index + i] = ++r->next_key;
    r->count += count;
    rows_change(r, LNV_LIST_CHANGE_INSERT, index, count);
}

static void rows_remove(SoakRows *r, uint32_t index, uint32_t count)
{
    memmove(&r->keys[index], &r->keys[index + count], (r->count - index - count) * sizeof(r->keys[0]));
    r->count -= count;
    rows_change(r, LNV_LIST_CHANGE_REMOVE, index, count);
}

static LnvResult row_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void row_bind(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    char text[64];
    LNV_UNUSED(user);
    (void)snprintf(text, sizeof(text), "Row %u, item %llu", (unsigned)index, (unsigned long long)rows_key(model, index));
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, text);
}

/* ---- events ------------------------------------------------------------------------- */

static void soak_event(Soak *s, LnvEvent *e)
{
    e->window_id = lnv_window_id(s->window);
    e->timestamp_ns = lnv_time_now_ns();
    soak_must(s, lnv_ui_push_event(s->ui, e), "an event");
}

static void soak_wheel(Soak *s, LnvNode over, float notches)
{
    LnvEvent e;
    const LnvRect r = lnv_node_bounds(s->ui, over);
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_POINTER_WHEEL;
    e.u.pointer.x = r.x + r.w * 0.5f;
    e.u.pointer.y = r.y + r.h * 0.5f;
    e.u.pointer.wheel_y = notches;
    soak_event(s, &e);
}

static void soak_type(Soak *s, const char *utf8)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_TEXT_INPUT;
    e.u.text.text = utf8;
    soak_event(s, &e);
}

static void soak_key(Soak *s, LnvKey key, LnvKeyMods mods)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_KEY_DOWN;
    e.u.key.key = key;
    e.u.key.mods = mods;
    soak_event(s, &e);
    e.type = LNV_EVENT_KEY_UP;
    soak_event(s, &e);
}

/* ---- the loads ------------------------------------------------------------------------ */

typedef struct SoakLoad {
    const char *name;
    void (*frame)(Soak *s, uint32_t frame);
    void (*stop)(Soak *s);
} SoakLoad;

static void windows_close(Soak *s)
{
    lnv_window_destroy(s->second);
    s->second = NULL;
    if (lnv_dialog_is_open(s->ui, s->dialog)) lnv_dialog_close(s->ui, s->dialog, LNV_DIALOG_RESULT_CANCEL);
}

static void windows_frame(Soak *s, uint32_t frame)
{
    const uint32_t at = frame % 24u;
    if (at == 0u) {
        LnvWindowDesc d = lnv_window_desc_default();
        LnvNode column = { 0u };
        uint32_t i;
        d.title = "Soak, the second";
        d.width = 360 + (int32_t)soak_random(s, 200u);
        d.height = 240;
        d.ui = true;
        soak_must(s, lnv_window_create(s->app, &d, &s->second), "the second window");
        if (s->second != NULL) soak_must(s, lnv_ui_register_builtin_widgets(lnv_window_ui(s->second), LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC), "the controls");
        for (i = 0u; i < 9u && s->second != NULL; ++i) {
            LnvUi *ui = lnv_window_ui(s->second);
            LnvNode n = { 0u };
            soak_must(s, lnv_node_create(ui, i == 0u ? LNV_WIDGET_COLUMN : i % 2u != 0u ? LNV_WIDGET_BUTTON : LNV_WIDGET_TEXT, &n), "a control");
            if (i != 0u) (void)lnv_node_set_string(ui, n, LNV_PROP_TEXT, "Something to draw");
            soak_must(s, lnv_node_append(ui, i == 0u ? lnv_ui_root(ui) : column, n), "adding a control");
            if (i == 0u) column = n;
        }
    } else if (at == 12u) {
        lnv_window_destroy(s->second);
        s->second = NULL;
        soak_must(s, lnv_dialog_open(s->ui, s->dialog, s->column), "the dialog");
    } else if (at == 20u) {
        lnv_dialog_close(s->ui, s->dialog, LNV_DIALOG_RESULT_ACCEPT);
    }
}

static void theme_stop(Soak *s) { (void)lnv_app_set_theme(s->app, NULL); }

static void theme_frame(Soak *s, uint32_t frame)
{
    LnvBuiltinThemeOptions o = lnv_builtin_theme_options_default();
    LnvTheme *theme = NULL;
    if (frame % 6u != 0u) return;
    o.accent = lnv_color8((uint8_t)(40u + soak_random(s, 200u)), (uint8_t)soak_random(s, 160u), (uint8_t)(90u + soak_random(s, 160u)), 255u);
    soak_must(s, lnv_theme_create_builtin(s->ctx, frame % 12u == 0u ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, &o, &theme), "a theme");
    if (theme == NULL) return;
    soak_must(s, lnv_app_set_theme(s->app, theme), "setting a theme");
    lnv_theme_release(theme);
}

static void list_stop(Soak *s)
{
    SoakRows *r = &s->rows;
    if (r->count > SOAK_ROWS) rows_remove(r, SOAK_ROWS, r->count - SOAK_ROWS);
    if (r->count < SOAK_ROWS) rows_insert(r, r->count, SOAK_ROWS - r->count);
    if (!s->varied) {                                          /* the same numbers again in the next round */
        uint32_t i;
        r->next_key = 0u;
        for (i = 0u; i < SOAK_ROWS; ++i) r->keys[i] = ++r->next_key;
        rows_change(r, LNV_LIST_CHANGE_RESET, 0u, 0u);
    }
    (void)lnv_list_view_scroll_to_index(s->ui, s->list, 0u, LNV_LIST_SCROLL_START, false);
}

static void list_frame(Soak *s, uint32_t frame)
{
    SoakRows *r = &s->rows;
    const uint32_t n = 1u + soak_random(s, 20u);
    soak_wheel(s, s->list, frame / 40u % 2u == 0u ? -3.0f : 3.0f);
    if (frame % 3u == 0u && r->count + n <= SOAK_ROWS_MOST) rows_insert(r, soak_random(s, r->count + 1u), n);
    if (frame % 3u == 1u && r->count > n + 100u) rows_remove(r, soak_random(s, r->count - n + 1u), n);
}

static void text_stop(Soak *s)
{
    (void)lnv_node_set_string(s->ui, s->area, LNV_PROP_TEXT, "");
    (void)lnv_node_set_string(s->ui, s->field, LNV_PROP_TEXT, "");
}

static void text_frame(Soak *s, uint32_t frame)
{
    static const char *const words[] = { "the ", "quick ", "\xC3\xA9t\xC3\xA9 ", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D ", "\xF0\x9F\x98\x80",
                                         "\xE0\xB8\xAA\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\xAA\xE0\xB8\x94\xE0\xB8\xB5 ", "\n" };
    char letter[4];
    const uint32_t cp = 0x4E00u + s->letter % 6000u;    /* an ideograph, another one each time */
    if (frame % 200u == 0u) soak_must(s, lnv_node_focus(s->ui, frame % 400u == 0u ? s->area : s->field, LNV_FOCUS_PROGRAM), "the focus");
    if (frame % 200u == 199u) {
        text_stop(s);
        return;
    }
    letter[0] = (char)(uint8_t)(0xE0u | cp >> 12);
    letter[1] = (char)(uint8_t)(0x80u | (cp >> 6 & 0x3Fu));
    letter[2] = (char)(uint8_t)(0x80u | (cp & 0x3Fu));
    letter[3] = '\0';
    ++s->letter;
    soak_type(s, letter);
    soak_type(s, words[soak_random(s, (uint32_t)(sizeof(words) / sizeof(words[0])) - (frame % 400u < 200u ? 0u : 1u))]);
    if (frame % 9u == 0u) soak_key(s, LNV_KEY_BACKSPACE, 0u);
    if (frame % 31u == 0u) soak_key(s, (LnvKey)'z', LNV_MOD_PRIMARY);
}

static void images_show(Soak *s, uint32_t i, LnvRender2DImage image)
{
    LnvRender2D *r2d = lnv_app_render2d(s->app);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_IMAGE;
    v.u.image = image;
    soak_must(s, lnv_node_set(s->ui, s->pictures[i], LNV_PROP_SOURCE, &v), "showing a picture");
    if (s->images[i].id != 0u) lnv_render2d_image_destroy(r2d, s->images[i]);
    s->images[i] = image;
}

static void images_ready(Soak *s, bool show)
{
    LnvImageReadyView v = lnv_image_ready_view_init();
    while (lnv_image_provider_poll_ready(s->provider, &v)) {
        if (v.status == LNV_IMAGE_STATUS_READY && show) {
            LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
            LnvRender2DImage image = { 0u };
            d.width = v.width;
            d.height = v.height;
            d.pixels = v.rgba_pixels;
            soak_must(s, lnv_render2d_image_create(lnv_app_render2d(s->app), &d, &image), "a picture on the GPU");
            if (image.id != 0u) images_show(s, (uint32_t)(s->shown++ % SOAK_PICTURES), image);
        } else if (v.status == LNV_IMAGE_STATUS_FAILED) {
            soak_must(s, v.error, "decoding a picture");
        }
        lnv_image_provider_release(s->provider, v.req_id);
        v = lnv_image_ready_view_init();
    }
}

static void images_stop(Soak *s)
{
    const LnvRender2DImage none = { 0u };
    LnvImageProviderStats st = lnv_image_provider_stats_init();
    uint32_t i;
    for (i = 0u; i < 2000u; ++i) {
        images_ready(s, false);
        if (lnv_image_provider_get_stats(s->provider, &st) != LNV_OK || st.inflight_requests + st.queued_requests == 0u) break;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    images_ready(s, false);
    for (i = 0u; i < SOAK_PICTURES; ++i) images_show(s, i, none);
    lnv_image_provider_clear_cache(s->provider);
}

static void images_frame(Soak *s, uint32_t frame)
{
    images_ready(s, true);
    if (frame % 4u == 0u) {
        LnvImageRequestDesc d = lnv_image_request_desc_default();
        LnvImageReqId id = 0u;
        d.uri = "file:///" LNV_SOAK_PICTURE;
        d.target_width = 40u + soak_random(s, 500u);
        d.target_height = 40u + soak_random(s, 300u);
        d.fit_mode = 1u;
        d.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
        soak_must(s, lnv_image_provider_request(s->provider, &d, &id, NULL), "asking for a picture");
    }
}

static void audio_stop(Soak *s)
{
    uint32_t i;
    for (i = 0u; i < SOAK_STREAMS; ++i) {
        if (s->streams[i].id != 0u) lnv_audio_stream_destroy(s->out, s->streams[i]);
        s->streams[i].id = 0u;
    }
    if (s->out != NULL) lnv_audio_output_close(s->out);
    s->out = NULL;
}

static void audio_frame(Soak *s, uint32_t frame)
{
    uint32_t i, k;
    if (frame % 120u == 0u) {
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        audio_stop(s);
        od.mode = LNV_AUDIO_MODE_STANDARD;
        od.spec.format = LNV_AUDIO_FMT_F32;
        od.spec.sample_rate = 48000u;
        od.spec.channels = 2u;
        od.desired_period_frames = 480u;
        soak_must(s, lnv_audio_output_open(s->engine, &od, &s->out), "the audio output");
        for (i = 0u; i < SOAK_STREAMS && s->out != NULL; ++i) {
            LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
            sd.source_spec = od.spec;
            sd.source_spec.sample_rate = i % 2u == 0u ? 48000u : 44100u;
            sd.ring_capacity_frames = 8192u;
            soak_must(s, lnv_audio_stream_create(s->out, &sd, &s->streams[i]), "a stream");
            soak_must(s, lnv_audio_stream_play(s->out, s->streams[i]), "playing");
        }
    }
    if (s->out == NULL) return;
    for (k = 0u; k < 4u; ++k) {
        float mixed[2 * 480];
        for (i = 0u; i < SOAK_STREAMS; ++i) {
            uint32_t written = 0u;
            (void)lnv_audio_stream_write_pcm(s->out, s->streams[i], s->pcm, 480u, &written);
        }
        soak_must(s, lnv_audio_output_render_offline(s->out, mixed, 480u), "mixing");
    }
    if (frame % 7u == 0u) {
        soak_must(s, lnv_audio_stream_seek_reset(s->out, s->streams[soak_random(s, SOAK_STREAMS)], (int64_t)soak_random(s, 60000u) * LNV_NS_PER_MS), "a jump");
    }
    soak_must(s, lnv_audio_output_poll(s->out), "the audio poll");
}

static void lost_frame(Soak *s, uint32_t frame)
{
    if (frame % 20u != 5u) return;                       /* also where a round has only some twenty pictures */
    soak_must(s, lnv_gpu_device_simulate_loss(lnv_app_device(s->app)), "losing the device");
    ++s->losses;
}

static void resize_stop(Soak *s) { (void)lnv_platform_window_set_size(lnv_window_platform(s->window), 900, 680); }

static void resize_frame(Soak *s, uint32_t frame)
{
    const int32_t a = (int32_t)(frame % 60u), d = a < 30 ? a : 60 - a;
    (void)lnv_platform_window_set_size(lnv_window_platform(s->window), 900 + d * 10, 680 - d * 8);
}

static const SoakLoad g_loads[] = {
    { "windows", windows_frame, windows_close }, { "theme", theme_frame, theme_stop },   { "list", list_frame, list_stop },
    { "text", text_frame, text_stop },           { "images", images_frame, images_stop }, { "audio", audio_frame, audio_stop },
    { "lost", lost_frame, NULL },                { "resize", resize_frame, resize_stop },
};
enum { SOAK_LOADS = (int)(sizeof(g_loads) / sizeof(g_loads[0])) };

/* ---- the whole ------------------------------------------------------------------------- */

static LnvNode soak_add(Soak *s, LnvNode parent, uint32_t type, float height)
{
    LnvNode n = { 0u };
    soak_must(s, lnv_node_create(s->ui, type, &n), "a control");
    if (height > 0.0f) soak_must(s, lnv_node_set_length(s->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(height)), "a height");
    if (parent.id != 0u) soak_must(s, lnv_node_append(s->ui, parent, n), "adding a control");
    return n;
}

static bool soak_setup(Soak *s, bool software)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc fd = lnv_image_scheme_desc_default();
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvNode row, text;
    uint32_t i;
    s->touched = lnv_allocator_init();
    s->touched.alloc = touched_alloc;
    s->touched.realloc = touched_realloc;
    s->touched.free = touched_free;
    s->touched.user = (void *)(uintptr_t)lnv_default_allocator();
    memset(g_stats, 0xA5, sizeof(g_stats));
    memset(g_frame_us, 0xA5, sizeof(g_frame_us));
    soak_must(s, lnv_tracking_allocator_init(&s->heap, &s->touched), "the heap");
    cd.allocator = &s->heap.iface;
    soak_must(s, lnv_context_create(&cd, &s->ctx), "the context");
    if (s->failed != NULL) return false;
    if (software) gd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "Lunivect soak";
    ad.frame_stats_capacity = (uint32_t)SOAK_FRAMES_KEPT; /* a round of a long run has thousands */
    ad.gpu = &gd;
    soak_must(s, lnv_app_create(s->ctx, &ad, &s->app), "the app");
    if (s->failed != NULL) return false;
    wd.title = "Lunivect soak";
    wd.width = 900;
    wd.height = 680;
    wd.ui = true;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    soak_must(s, lnv_window_create(s->app, &wd, &s->window), "the window");
    if (s->failed != NULL) return false;
    s->ui = lnv_window_ui(s->window);
    soak_must(s, lnv_ui_register_builtin_widgets(s->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO), "the controls");
    s->column = soak_add(s, lnv_ui_root(s->ui), LNV_WIDGET_COLUMN, 0.0f);
    s->field = soak_add(s, s->column, LNV_WIDGET_TEXT_FIELD, 32.0f);
    s->area = soak_add(s, s->column, LNV_WIDGET_TEXT_AREA, 180.0f);
    row = soak_add(s, s->column, LNV_WIDGET_ROW, 120.0f);
    for (i = 0u; i < SOAK_PICTURES; ++i) {
        s->pictures[i] = soak_add(s, row, LNV_WIDGET_IMAGE, 110.0f);
        (void)lnv_node_set_length(s->ui, s->pictures[i], LNV_PROP_WIDTH, lnv_length_dp(130.0f));
    }
    s->list = soak_add(s, s->column, LNV_WIDGET_LIST_VIEW, 300.0f);
    (void)lnv_node_set_float(s->ui, s->list, LNV_PROP_ITEM_EXTENT, 24.0f);
    {
        const LnvNode nowhere = { 0u };
        LnvNode inside;
        s->dialog = soak_add(s, nowhere, LNV_WIDGET_DIALOG, 0.0f);
        inside = soak_add(s, s->dialog, LNV_WIDGET_COLUMN, 0.0f);
        text = soak_add(s, inside, LNV_WIDGET_TEXT, 0.0f);
        (void)lnv_node_set_string(s->ui, text, LNV_PROP_TEXT, "A dialog");
        (void)soak_add(s, inside, LNV_WIDGET_BUTTON, 32.0f);
    }
    s->rows.base.vtbl = &g_rows;
    for (i = 0u; i < SOAK_ROWS; ++i) s->rows.keys[i] = ++s->rows.next_key;
    s->rows.count = SOAK_ROWS;
    del.create_item = row_create;
    del.bind_item = row_bind;
    soak_must(s, lnv_list_view_set_delegate(s->ui, s->list, &del), "the rows");
    soak_must(s, lnv_list_view_set_model(s->ui, s->list, &s->rows.base), "the rows");
    soak_must(s, lnv_dir_file_system_create(&s->heap.iface, LNV_SOAK_PICTURE_DIR, &s->files), "the folder of the pictures");
    soak_must(s, lnv_image_provider_create(s->ctx, &pd, &s->provider), "the image provider");
    fd.scheme = "file";
    fd.fetch = lnv_image_fetch_file;
    fd.user = s->files;
    soak_must(s, lnv_image_provider_register_scheme(s->provider, &fd), "the image provider");
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    soak_must(s, lnv_audio_engine_create(s->ctx, &ed, &s->engine), "the audio engine");
    for (i = 0u; i < 2u * 960u; ++i) s->pcm[i] = (float)((i * 37u) % 200u) * 0.001f - 0.1f;
    return s->failed == NULL;
}

/* What is left afterwards is a leak whatever soak_judge says. */
static uint64_t soak_teardown(Soak *s)
{
    LnvAllocStats st;
    if (s->ui != NULL && s->list.id != 0u) (void)lnv_list_view_set_model(s->ui, s->list, NULL);
    lnv_image_provider_destroy(s->provider);
    lnv_dir_file_system_destroy(s->files);
    lnv_audio_engine_destroy(s->engine);
    lnv_window_destroy(s->window);
    lnv_app_destroy(s->app);
    lnv_context_destroy(s->ctx);
    lnv_tracking_allocator_stats(&s->heap, &st);
    lnv_tracking_allocator_destroy(&s->heap);
    return st.live_count;
}

/* As many frames as the first time, which took `ns`: each round does the same work. */
static bool soak_frames(Soak *s, const SoakLoad *load, int64_t ns, uint32_t *frames)
{
    const int64_t until = lnv_time_now_ns() + ns;
    uint32_t frame = 0u;
    bool quit = false;
    if (!s->varied) {
        s->random = 12345u;
        s->letter = 0u;
    }
    while ((frames != NULL && *frames != 0u ? frame < *frames : lnv_time_now_ns() < until) && !quit && s->failed == NULL) {
        if (load != NULL) load->frame(s, frame);
        ++frame;
        soak_must(s, lnv_app_poll(s->app, &quit), "a frame");
    }
    if (load != NULL && load->stop != NULL) load->stop(s);
    if (frames != NULL) *frames = frame;
    if (quit && s->failed == NULL) s->failed = "the app wants to end";
    return s->failed == NULL;
}

static int by_size(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* The frames of the first window since `since_ns`. */
static uint32_t soak_frame_times(const Soak *s, int64_t since_ns, double out[SOAK_WHAT_COUNT])
{
    LnvFrameStats *const stats = g_stats;
    double *const us = g_frame_us;
    const uint32_t n = lnv_app_frame_stats(s->app, stats, (uint32_t)SOAK_FRAMES_KEPT);
    uint32_t i, k = 0u;
    for (i = 0u; i < n; ++i) {
        if (stats[i].window_id != lnv_window_id(s->window) || stats[i].t_record_begin_ns < since_ns) continue;
        us[k++] = (double)(stats[i].t_submit_end_ns - stats[i].t_record_begin_ns) / 1e3;
    }
    if (k == 0u) return 0u;
    qsort(us, k, sizeof(us[0]), by_size);
    out[SOAK_FRAME_US] = us[k / 2u];
    out[SOAK_FRAME_P99_US] = us[(uint32_t)((double)(k - 1u) * 0.99)];
    return k;
}

typedef enum SoakLeak { SOAK_LEAK_NONE, SOAK_LEAK_MEMORY, SOAK_LEAK_HANDLE, SOAK_LEAK_WINDOW, SOAK_LEAK_DEVICE } SoakLeak;

/* To see that a leak is found: a little of it in each round. */
static void soak_leak(Soak *s, SoakLeak leak)
{
    if (leak == SOAK_LEAK_MEMORY) {
        uint32_t i;
        for (i = 0u; i < 16u; ++i) (void)lnv_alloc(&s->heap.iface, 1024u, 16u);
    } else if (leak == SOAK_LEAK_HANDLE) {
        uint32_t i;
        for (i = 0u; i < 3u; ++i) {
            LnvFileSystem *fs = NULL;
            LnvFile *f = NULL;
            if (lnv_dir_file_system_create(lnv_default_allocator(), LNV_SOAK_PICTURE_DIR, &fs) == LNV_OK) (void)fs->open_read(fs->user, LNV_SOAK_PICTURE, &f);
        }
    } else if (leak == SOAK_LEAK_WINDOW) {
        LnvWindowDesc d = lnv_window_desc_default();
        LnvWindow *w = NULL;
        d.ui = true;
        d.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
        (void)lnv_window_create(s->app, &d, &w);
    } else if (leak == SOAK_LEAK_DEVICE) {
        /* 2 MB that the driver has: they are gone when the device is lost. */
        static const uint32_t pixels[1024 * 512] = { 0u };
        LnvGpuTextureDesc d = lnv_gpu_texture_desc_default();
        const LnvGpuTextureData data = { pixels, 1024u * 4u };
        LnvGpuTexture t = { 0u };
        d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        d.width = 1024u;
        d.height = 512u;
        d.usage = LNV_GPU_TEXTURE_SAMPLED;
        soak_must(s, lnv_gpu_texture_create(lnv_app_device(s->app), &d, &data, &t), "a texture to forget");
    }
}

static const SoakLeak g_leaks[] = { SOAK_LEAK_MEMORY, SOAK_LEAK_HANDLE, SOAK_LEAK_WINDOW, SOAK_LEAK_DEVICE };
static const char *const g_leak_names[] = { "memory", "handle", "window", "device" };

int main(int argc, char **argv)
{
    static Soak s;
    static double values[SOAK_WHAT_COUNT][SOAK_ROUNDS_MOST];
    const char *only = NULL;
    double minutes = 3.0;
    bool software = false, own_desktop = false;
    SoakLeak leak = SOAK_LEAK_NONE;
    uint32_t rounds, before, round = 0u, i, k, loads = 0u, frames_of[SOAK_LOADS] = { 0u };
    bool lost = false;
    int64_t slice, start;
    uint64_t left;
    LnvStrBuf csv;
    LnvGpuCaps caps;
    int a, bad = 0;

    for (a = 1; a < argc; ++a) {
        if (strcmp(argv[a], "--test-judge") == 0) return soak_test_judge();
        if (strcmp(argv[a], "--software") == 0) software = true;
        else if (strcmp(argv[a], "--own-desktop") == 0) own_desktop = true;
        else if (strcmp(argv[a], "--minutes") == 0 && a + 1 < argc) minutes = strtod(argv[++a], NULL);
        else if (strcmp(argv[a], "--only") == 0 && a + 1 < argc) only = argv[++a];
        else if (strcmp(argv[a], "--leak") == 0 && a + 1 < argc) {
            ++a;
            for (i = 0u; i < 4u; ++i) leak = strcmp(argv[a], g_leak_names[i]) == 0 ? g_leaks[i] : leak;
        } else {
            fprintf(stderr, "lnv_soak: what is \"%s\"?\n", argv[a]);
            return 2;
        }
    }
    if (!(minutes >= 0.5 && minutes <= 24.0 * 60.0)) {
        fprintf(stderr, "lnv_soak: --minutes wants 0.5 to 1440\n");
        return 2;
    }
    for (i = 0u; i < (uint32_t)SOAK_LOADS; ++i) {
        if (only != NULL && strstr(only, g_loads[i].name) == NULL) continue;
        ++loads;
        lost = lost || g_loads[i].frame == lost_frame;
    }
    if (loads == 0u) {
        fprintf(stderr, "lnv_soak: --only names no load\n");
        return 2;
    }
    if (own_desktop && !soak_own_desktop()) {
        fprintf(stderr, "lnv_soak: no desktop of its own here\n");
        return 2;
    }
    /* Five seconds for a round, and longer ones when there would be more than 120. */
    rounds = (uint32_t)(minutes * 60.0 / 5.0);
    rounds = rounds < SOAK_ROUNDS_LEAST ? SOAK_ROUNDS_LEAST : rounds > 120u ? 120u : rounds;
    before = soak_rounds_before_loss(rounds, lost, loads > 1u);
    slice = (int64_t)((minutes * 60e9 - 0.6e9 * (double)rounds) / ((double)rounds * (double)loads - (lost ? (double)before : 0.0)));
    if (slice < 100 * LNV_NS_PER_MS) slice = 100 * LNV_NS_PER_MS;

    /* A short run shows the same text in each round, so that the caches of text are full after the first ones and then nothing may grow at all.
     * A long run has time to fill them (4 MiB, about ten rounds) and shows something new all the time. */
    s.varied = minutes >= 10.0;
    s.random = 12345u;
    if (!soak_setup(&s, software)) {
        fprintf(stderr, "lnv_soak: %s: %s\n", s.failed, lnv_result_name(s.why));
        return 2;
    }
    lnv_strbuf_init(&csv, NULL);
    (void)lnv_strbuf_appendf(&csv, "round,seconds");
    for (k = 0u; k < (uint32_t)SOAK_WHAT_COUNT; ++k) (void)lnv_strbuf_appendf(&csv, ",%s", soak_name((SoakWhat)k));
    (void)lnv_strbuf_appendf(&csv, "\n");
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    (void)lnv_gpu_device_caps(lnv_app_device(s.app), &caps);
    printf("%u rounds of %u loads, %.1f s for each load, on %s\n", (unsigned)rounds, (unsigned)loads, (double)slice / 1e9, caps.device_name);

    start = lnv_time_now_ns();
    for (round = 0u; round < rounds && s.failed == NULL; ++round) {
        const int64_t round_start = lnv_time_now_ns();
        double now[SOAK_WHAT_COUNT];
        LnvAllocStats st;
        uint32_t frames;
        memset(now, 0, sizeof(now));
        for (i = 0u; i < (uint32_t)SOAK_LOADS; ++i) {
            if (only != NULL && strstr(only, g_loads[i].name) == NULL) continue;
            if (g_loads[i].frame == lost_frame && round < before) continue;
            if (!soak_frames(&s, &g_loads[i], slice, &frames_of[i])) {
                fprintf(stderr, "lnv_soak: round %u, %s: %s: %s\n", (unsigned)round + 1u, g_loads[i].name, s.failed, lnv_result_name(s.why));
                break;
            }
        }
        if (s.failed != NULL) break;
        soak_leak(&s, leak);
        (void)soak_frames(&s, NULL, 600 * LNV_NS_PER_MS, NULL);       /* what is no longer used is given back after a few frames */
        frames = soak_frame_times(&s, round_start, now);
        lnv_tracking_allocator_stats(&s.heap, &st);
        now[SOAK_HEAP_BYTES] = (double)st.live_bytes;
        now[SOAK_HEAP_BLOCKS] = (double)st.live_count;
        soak_read_process(caps.device_name, software, now);
        (void)lnv_strbuf_appendf(&csv, "%u,%.1f", (unsigned)round + 1u, (double)(lnv_time_now_ns() - start) / 1e9);
        for (k = 0u; k < (uint32_t)SOAK_WHAT_COUNT; ++k) {
            values[k][round] = now[k];
            (void)lnv_strbuf_appendf(&csv, ",%.0f", now[k]);
        }
        (void)lnv_strbuf_appendf(&csv, "\n");
        printf("%4u  heap %8.1f KB in %6.0f  process %7.1f MB  gpu %7.1f MB  handles %5.0f  threads %3.0f  frame %6.2f ms, p99 %6.2f, of %u\n",
               (unsigned)round + 1u, now[SOAK_HEAP_BYTES] / 1024.0, now[SOAK_HEAP_BLOCKS], now[SOAK_PROCESS_BYTES] / 1048576.0,
               now[SOAK_GPU_BYTES] / 1048576.0, now[SOAK_HANDLES], now[SOAK_THREADS], now[SOAK_FRAME_US] / 1e3, now[SOAK_FRAME_P99_US] / 1e3, (unsigned)frames);
        (void)fflush(stdout);
    }
    if (lnv_fs_write_all("soak.csv", lnv_strbuf_cstr(&csv), csv.len, LNV_FS_REPLACE) != LNV_OK) printf("soak.csv could not be written\n");
    lnv_strbuf_destroy(&csv);

    if (s.failed != NULL) {
        bad = 1;
    } else {
        LnvAppCounters c;
        lnv_app_counters(s.app, &c);
        printf("\nthe device was lost %llu times and came back %llu times, %llu pictures\n", (unsigned long long)s.losses,
               (unsigned long long)c.device_recoveries, (unsigned long long)s.shown);
        for (i = 0u; i < 2u; ++i) {
            const uint32_t from = i == 0u ? 0u : before, n = i == 0u ? before : rounds - before;
            const uint32_t skip = soak_rounds_left_out(values[SOAK_HEAP_BYTES] + from, values[SOAK_HEAP_BLOCKS] + from, n);
            if (n == 0u) continue;
            printf("rounds %u to %u, %s:\n", (unsigned)(from + skip) + 1u, (unsigned)(from + n),
                   i == 0u ? "with the same device" : "in which the device is lost");
            for (k = 0u; k < (uint32_t)SOAK_WHAT_COUNT; ++k) {
                const SoakTrend t = soak_judge((SoakWhat)k, values[k] + from, n, skip);
                printf("  %-14s level %14.0f  each round %+12.1f  growth %+14.0f of %12.0f  rising %.2f%s\n", soak_name((SoakWhat)k), t.level, t.slope,
                       t.growth, t.limit, t.rising, t.bad ? "  GROWS" : "");
                if (t.bad) bad = 1;
            }
        }
    }
    left = soak_teardown(&s);
    if (left != 0u) printf("%llu blocks were never freed\n", (unsigned long long)left);
    if (left != 0u && leak == SOAK_LEAK_NONE) bad = 1;
    printf("%s\n", bad != 0 ? "FAILED" : "passed");
    return bad;
}
