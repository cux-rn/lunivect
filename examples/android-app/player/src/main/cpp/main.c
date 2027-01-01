/*
 * A player for one piece of music: it is chosen in the window of the system, and goes on behind a locked screen.
 * docs/guides/10-android-app.md goes through it.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/audio.h"
#include "lunivect/media.h"
#include "lunivect/media_controls.h"
#include "lunivect/platform.h"
#include "lunivect/platform_android.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <string.h>

typedef struct Player {
    LnvContext *ctx;
    LnvApp *app;
    LnvPlatform *platform;
    LnvPlatformWindow *window;
    LnvUi *ui;
    LnvNode title, button;
    LnvStrBuf wanted;                       /* the file that is to be opened; empty: none */
    LnvAudioEngine *engine;
    LnvAudioOutput *output;
    LnvMediaPlayer *player;
    LnvMediaSource *source;
    LnvMediaControls *controls;
    bool playing;
} Player;

static void say(Player *p, const char *text) { (void)lnv_node_set_string(p->ui, p->title, LNV_PROP_TEXT, text); }

/* ==== What the user sees, here and on the lock screen ========================================= */

static void show(Player *p)
{
    LnvMediaTimeline t = lnv_media_timeline_default();
    LnvMediaPosition at;
    (void)lnv_node_set_string(p->ui, p->button, LNV_PROP_TEXT, p->playing ? "Pause" : "Play");
    if (p->controls == NULL || lnv_media_player_position(p->player, &at) != LNV_OK) return;
    t.position_ns = at.content_ns;
    t.duration_ns = at.duration_ns;
    t.sampled_mono_ns = at.host_time_ns;
    (void)lnv_media_controls_set_state(p->controls, p->playing ? LNV_MEDIA_PLAYBACK_PLAYING : LNV_MEDIA_PLAYBACK_PAUSED,
                                       LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_SEEK);
    (void)lnv_media_controls_set_timeline(p->controls, &t);
}

static void play(Player *p, bool on)
{
    if (p->source == NULL) return;
    if ((on ? lnv_media_player_play(p->player) : lnv_media_player_pause(p->player)) == LNV_OK) p->playing = on;
    show(p);
}

/* ==== The sound =============================================================================== */

/* A call has stopped it, or it goes on after the call; or the headphones were pulled out. */
static void on_audio(LnvAudioOutput *output, const LnvAudioEvent *event, void *user)
{
    Player *p = (Player *)user;
    (void)output;
    if (event->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) p->playing = false;
    else if (event->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED && event->value == LNV_AUDIO_SWITCHED_GOES_ON) p->playing = true;
    else return;
    show(p);
}

static void close_sound(Player *p)
{
    lnv_media_controls_destroy(p->controls);
    lnv_media_player_destroy(p->player);    /* before the source that it plays, and before the output */
    lnv_media_source_destroy(p->source);
    lnv_audio_output_close(p->output);
    lnv_audio_engine_destroy(p->engine);
    p->controls = NULL;
    p->player = NULL;
    p->source = NULL;
    p->output = NULL;
    p->engine = NULL;
}

static LnvResult open_sound(Player *p)
{
    LnvAudioEngineDesc engine = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc output = lnv_audio_output_desc_default();
    LnvMediaPlayerDesc player = lnv_media_player_desc_default();
    LnvMediaControlsDesc controls = lnv_media_controls_desc_default();
    LnvResult r;
    if (p->player != NULL) return LNV_OK;
    (void)lnv_platform_set_audio_session(p->platform, LNV_AUDIO_SESSION_PLAYBACK);
    r = lnv_audio_engine_create(p->ctx, &engine, &p->engine);
    output.on_event = on_audio;
    output.user = p;
    if (r == LNV_OK) r = lnv_audio_output_open(p->engine, &output, &p->output);
    player.audio_output = p->output;
    if (r == LNV_OK) r = lnv_media_player_create(p->ctx, &player, &p->player);
    if (r != LNV_OK) {
        close_sound(p);                     /* the next file tries again from the start */
        return r;
    }
    controls.app_id = "org.lunivect.example.player";
    controls.display_name = "Lunivect Player";
    controls.enable_bg_audio = true;        /* with LnvMediaPlaybackService in the manifest */
    if (lnv_media_controls_create(p->platform, p->window, &controls, &p->controls) != LNV_OK) p->controls = NULL;
    return LNV_OK;
}

/* ==== The file ================================================================================ */

/* What the user has chosen is no path: the player reads it through these. */
static int64_t file_read(void *user, void *out, size_t bytes)
{
    size_t got = 0u;
    return lnv_platform_file_read((LnvPlatformFile *)user, out, bytes, &got) == LNV_OK ? (int64_t)got : -1;
}

static int64_t file_seek(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    const LnvSeekOrigin from = origin == LNV_MEDIA_SEEK_SET ? LNV_SEEK_SET : origin == LNV_MEDIA_SEEK_CUR ? LNV_SEEK_CUR : LNV_SEEK_END;
    uint64_t at = 0u;
    return lnv_platform_file_seek((LnvPlatformFile *)user, offset, from, &at) == LNV_OK ? (int64_t)at : -1;
}

static int64_t file_tell(void *user) { return file_seek(user, 0, LNV_MEDIA_SEEK_CUR); }

static int64_t file_total(void *user)
{
    uint64_t size = 0u;
    return lnv_platform_file_size((LnvPlatformFile *)user, &size) == LNV_OK ? (int64_t)size : -1;
}

static void file_close(void *user) { (void)lnv_platform_file_close((LnvPlatformFile *)user); }

/* LNV_ERR_BUSY: it comes from the network, and the timer asks again. */
static LnvResult open_wanted(Player *p)
{
    LnvMediaReader reader;
    LnvMediaMetadata about = lnv_media_metadata_default();
    LnvMediaSource *source = NULL;
    LnvPlatformFile *file = NULL;
    LnvStrBuf name;
    LnvResult r = lnv_platform_file_open_uri(p->platform, p->wanted.data, LNV_PLATFORM_FILE_READ, &file);
    if (r != LNV_OK) return r;

    memset(&reader, 0, sizeof(reader));
    reader.size = (uint32_t)sizeof(reader);
    reader.read = file_read;
    reader.seek = file_seek;
    reader.tell = file_tell;
    reader.total_size = file_total;
    reader.close = file_close;
    reader.user = file;
    r = lnv_media_source_open_reader(p->ctx, &reader, NULL, &source);
    if (r != LNV_OK) {
        (void)lnv_platform_file_close(file);
        return r;
    }
    r = open_sound(p);
    if (r == LNV_OK) r = lnv_media_player_open(p->player, source);
    if (r != LNV_OK) {
        lnv_media_source_destroy(source);
        p->playing = false;
        return r;
    }
    lnv_media_source_destroy(p->source);    /* the one before */
    p->source = source;

    lnv_strbuf_init(&name, lnv_context_allocator(p->ctx));
    if (lnv_platform_file_display_name(p->platform, p->wanted.data, &name) == LNV_OK) say(p, name.data);
    about.title = name.data;
    if (p->controls != NULL) (void)lnv_media_controls_set_metadata(p->controls, &about);
    lnv_strbuf_destroy(&name);
    play(p, true);
    return LNV_OK;
}

static void try_wanted(Player *p)
{
    LnvResult r;
    if (p->wanted.len == 0u) return;
    r = open_wanted(p);
    if (r == LNV_ERR_BUSY) {
        say(p, "Fetching it ...");
        return;
    }
    if (r != LNV_OK) say(p, lnv_result_name(r));
    lnv_strbuf_clear(&p->wanted);
}

static void want(Player *p, const char *uri)
{
    lnv_strbuf_clear(&p->wanted);
    if (lnv_strbuf_append_cstr(&p->wanted, uri) == LNV_OK) try_wanted(p);
}

static void on_choose(LnvUi *ui, LnvUiEvent *event, void *user)
{
    static const LnvFileDialogFilter kinds[] = {{"Music", "mp3;m4a;flac;ogg;wav"}};
    Player *p = (Player *)user;
    LnvFileDialogDesc d = lnv_file_dialog_desc_default();
    (void)ui;
    (void)event;
    d.parent = p->window;
    d.filters = kinds;
    d.filter_count = 1u;
    (void)lnv_platform_show_file_dialog(p->platform, &d);     /* returns at once; then comes LNV_EVENT_FILE_DIALOG */
}

/* ==== The application ========================================================================= */

static void on_play(LnvUi *ui, LnvUiEvent *event, void *user)
{
    Player *p = (Player *)user;
    (void)ui;
    (void)event;
    play(p, !p->playing);
}

static bool on_event(void *user, LnvApp *app, const LnvEvent *event)
{
    Player *p = (Player *)user;
    (void)app;
    if (event->type == LNV_EVENT_FILE_DIALOG) {
        if (event->u.dialog.result == LNV_OK && event->u.dialog.path_count != 0u) want(p, event->u.dialog.paths[0]);
    } else if (event->type == LNV_EVENT_OPEN_FILES) {         /* "Open with" in another program */
        if (event->u.open_files.count != 0u) want(p, event->u.open_files.paths[0]);
    } else if (event->type == LNV_EVENT_MEDIA_CONTROL) {      /* the lock screen, the headphones */
        switch (event->u.media_control.cmd) {
        case LNV_MEDIA_CMD_PLAY: play(p, true); break;
        case LNV_MEDIA_CMD_PAUSE: play(p, false); break;
        case LNV_MEDIA_CMD_TOGGLE: play(p, !p->playing); break;
        case LNV_MEDIA_CMD_SEEK_TO:
            if (p->source != NULL) (void)lnv_media_player_seek(p->player, event->u.media_control.position_ns, LNV_MEDIA_SEEK_EXACT);
            show(p);
            break;
        default: break;
        }
    }
    return false;                           /* and what the application does by itself */
}

/* Also while the screen is locked, when nothing is drawn. */
static void on_timer(LnvApp *app, int64_t now_ns, void *user)
{
    Player *p = (Player *)user;
    LnvMediaPlayerEvent event;
    (void)app;
    (void)now_ns;
    try_wanted(p);
    if (p->output != NULL) (void)lnv_audio_output_poll(p->output);
    while (p->player != NULL && lnv_media_player_poll_event(p->player, &event)) {
        if (event.type == LNV_MEDIA_EVENT_ENDED) play(p, false);
    }
}

static LnvResult make_page(Player *p)
{
    LnvUi *ui = p->ui;
    LnvNode page = {0u}, choose = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    LnvResult r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &p->title);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &choose);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &p->button);
    if (r != LNV_OK) return r;

    (void)lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    (void)lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    (void)lnv_node_set_string(ui, p->title, LNV_PROP_TEXT, "Nothing chosen yet");
    (void)lnv_node_set_string(ui, choose, LNV_PROP_TEXT, "Choose music");
    (void)lnv_node_set_string(ui, p->button, LNV_PROP_TEXT, "Play");
    r = lnv_node_on(ui, choose, LNV_UI_EVENT_CLICK, 0, on_choose, p, NULL);
    if (r == LNV_OK) r = lnv_node_on(ui, p->button, LNV_UI_EVENT_CLICK, 0, on_play, p, NULL);

    if (r == LNV_OK) r = lnv_node_append(ui, page, p->title);
    if (r == LNV_OK) r = lnv_node_append(ui, page, choose);
    if (r == LNV_OK) r = lnv_node_append(ui, page, p->button);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    return r;
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    Player player;
    Player *p = &player;
    LnvAppDesc about = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvWindow *window = NULL;
    LnvResult r;
    (void)game_activity;
    (void)saved_state;
    (void)saved_state_size;

    memset(p, 0, sizeof(*p));
    if (lnv_context_create(NULL, &p->ctx) != LNV_OK) return;
    lnv_strbuf_init(&p->wanted, lnv_context_allocator(p->ctx));
    about.callbacks.event = on_event;
    about.callbacks.user = p;
    r = lnv_app_create(p->ctx, &about, &p->app);
    win.ui = true;
    if (r == LNV_OK) r = lnv_window_create(p->app, &win, &window);
    if (r == LNV_OK) {
        p->platform = lnv_app_platform(p->app);
        p->window = lnv_window_platform(window);
        p->ui = lnv_window_ui(window);
        r = make_page(p);
    }
    if (r == LNV_OK) r = lnv_app_set_timer(p->app, 250 * LNV_NS_PER_MS, on_timer, p);
    if (r == LNV_OK) (void)lnv_app_run(p->app);

    close_sound(p);
    lnv_strbuf_destroy(&p->wanted);
    lnv_window_destroy(window);
    lnv_app_destroy(p->app);
    lnv_context_destroy(p->ctx);
}
