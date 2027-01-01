/*
 * See sound.h. It is how a player is written on a phone: say what the sound is for, tell the system what plays, look after the player with
 * a timer, and leave calls and headphones to the audio engine, which tells what it has done.
 * SPDX-License-Identifier: MIT
 */
#include "sound.h"

#include "lunivect/core/thread.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define DT_PI 3.14159265358979323846

/* ==== The music =============================================================================== */

static void put_u32(uint8_t *at, uint32_t v)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) at[i] = (uint8_t)(v >> (8u * i));
}

/* A tone that dies away. What does not fit at the end goes on at the beginning. */
static void music_tone(float *work, uint32_t at, double hz, float loud, float fades)
{
    const uint32_t total = DT_MUSIC_RATE * DT_MUSIC_SECONDS, n = DT_MUSIC_RATE * 5u / 2u;
    const double w = 2.0 * DT_PI * hz / DT_MUSIC_RATE, turn = 2.0 * cos(w);
    double a = 0.0, b = -sin(w);                               /* the last value and the one before it: no sine for each sample */
    const float k = powf(0.001f, fades / (float)n);
    float g = loud;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        const float in = i < 160u ? (float)i / 160.0f : 1.0f;  /* no click */
        const double next = turn * a - b;
        work[(at + i) % total] += (float)a * g * in;
        b = a;
        a = next;
        g *= k;
    }
}

void dt_music_make(uint8_t *out, float *work)
{
    static const uint8_t k_chord[4][4] = {{0u, 7u, 12u, 16u}, {9u, 12u, 16u, 21u}, {5u, 9u, 12u, 17u}, {7u, 11u, 14u, 19u}};
    static const uint8_t k_order[8] = {0u, 1u, 2u, 3u, 2u, 1u, 2u, 1u};
    const uint32_t total = DT_MUSIC_RATE * DT_MUSIC_SECONDS;
    uint32_t i;
    memset(work, 0, (size_t)total * sizeof(work[0]));
    for (i = 0u; i < DT_MUSIC_SECONDS * 4u; ++i) {             /* four in a second, and another chord every three */
        const uint8_t *chord = k_chord[i / 12u % 4u];
        const uint32_t at = i * (DT_MUSIC_RATE / 4u);
        music_tone(work, at, 261.63 * pow(2.0, chord[k_order[i % 8u]] / 12.0), 0.16f, 1.6f);
        if (i % 12u == 0u) music_tone(work, at, 130.81 * pow(2.0, chord[0] / 12.0), 0.22f, 1.0f);
    }
    memcpy(out, "RIFF", 4u);
    put_u32(out + 4u, DT_MUSIC_BYTES - 8u);
    memcpy(out + 8u, "WAVEfmt ", 8u);
    put_u32(out + 16u, 16u);
    put_u32(out + 20u, 1u | 1u << 16u);                        /* PCM, one channel */
    put_u32(out + 24u, DT_MUSIC_RATE);
    put_u32(out + 28u, DT_MUSIC_RATE * 2u);
    put_u32(out + 32u, 2u | 16u << 16u);
    memcpy(out + 36u, "data", 4u);
    put_u32(out + 40u, total * 2u);
    for (i = 0u; i < total; ++i) {
        const float v = work[i] > 1.0f ? 1.0f : work[i] < -1.0f ? -1.0f : work[i];
        const int32_t s = (int32_t)(v * 32767.0f);
        out[44u + i * 2u] = (uint8_t)((uint32_t)s & 0xffu);
        out[45u + i * 2u] = (uint8_t)((uint32_t)s >> 8u & 0xffu);
    }
}

/* ==== Away ==================================================================================== */

void dt_away_begin(DtAway *a, int64_t now_ns, int64_t at_ns)
{
    a->on = true;
    a->from_ns = now_ns;
    a->heard_ns = 0;
    a->last_ns = at_ns;
}

void dt_away_look(DtAway *a, int64_t at_ns, int64_t length_ns)
{
    if (!a->on) return;
    if (at_ns >= 0 && a->last_ns >= 0) a->heard_ns += at_ns >= a->last_ns ? at_ns - a->last_ns : at_ns - a->last_ns + length_ns;       /* from the beginning again */
    a->last_ns = at_ns;
}

void dt_away_jump(DtAway *a, int64_t at_ns)
{
    if (a->on) a->last_ns = at_ns;
}

bool dt_away_end(DtAway *a, int64_t now_ns, bool *good)
{
    const int64_t took = now_ns - a->from_ns;
    if (!a->on) return false;
    a->on = false;
    *good = a->heard_ns >= took - took / 5;
    return took >= 5 * LNV_NS_PER_SEC;
}

/* ==== What the page says ====================================================================== */

static const char *const k_done[DT_SOUND_DONE_COUNT] = {
    "1. 放着音乐锁屏 10 秒再打开：音乐没有停", "2. 锁屏上有名字和按钮：按暂停，再按播放", "3. 拔掉耳机或关掉蓝牙耳机：音乐自己停（没有耳机就跳过）",
    "4. 来电话或闹钟响时停，过后自己接着放（可以跳过）"};

/* A computer goes on playing behind a locked screen, and nobody calls. "": not there. */
static const char *const k_done_computer[DT_SOUND_DONE_COUNT] = {
    "", "1. 按键盘上的播放键，或者耳机上的：音乐停。再按：又放。菜单栏右边的控制中心里也有它的名字和按钮", "2. 拔掉耳机或关掉蓝牙耳机：音乐停（没有耳机就跳过）", ""};

static const char *sound_what(const DtPages *p, uint32_t what) { return p->computer ? k_done_computer[what] : k_done[what]; }

static void sound_done(DtPages *p, uint32_t what, bool done)
{
    char path[16], text[192];
    const char *says = sound_what(p, what);
    if (done && !p->sound.done[what]) dt_report_line(p->report, "声音：做到：%s", says);
    p->sound.done[what] = done;
    (void)snprintf(path, sizeof(path), "snd.s%u", (unsigned)what);
    (void)snprintf(text, sizeof(text), "%s %s", done ? "✓" : "○", says);
    if (says[0] == '\0') text[0] = '\0';
    dt_pages_say(p, path, text);
}

/* In the line below the buttons, and in the report. */
static void sound_say(DtPages *p, const char *format, ...) LNV_PRINTF_FORMAT(2, 3);
static void sound_say(DtPages *p, const char *format, ...)
{
    char text[256];
    va_list args;
    va_start(args, format);
    if (vsnprintf(text, sizeof(text), format, args) < 0) text[0] = '\0';
    va_end(args);
    dt_pages_say(p, "snd.said", text);
    dt_report_line(p->report, "声音：%s", text);
}

/* The user wants it, and the system lets it. */
static bool music_plays(const DtPages *p) { return p->sound.music_on && !p->sound.stopped; }

static void sound_buttons(DtPages *p)
{
    dt_pages_say(p, "snd.music", music_plays(p) ? "停下音乐" : "放音乐");
    dt_pages_say(p, "snd.film", p->sound.film_on ? "停下短片" : p->sound.making ? "正在录……" : "放短片");
}

/* ==== The players ============================================================================= */

static void sound_tell_system(DtPages *p);

static void on_audio(LnvAudioOutput *output, const LnvAudioEvent *event, void *user)
{
    DtPages *p = (DtPages *)user;
    LNV_UNUSED(output);
    if (event->kind == LNV_AUDIO_EVENT_UNDERRUN) dt_report_line(p->report, "声音：来不及，断了一下");
    if (event->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) {
        p->sound.stopped = true;
    } else if (event->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED && event->value == LNV_AUDIO_SWITCHED_GOES_ON) {
        p->sound.stopped = false;
        sound_say(p, "自己接着放了");
        if (p->sound.taken) sound_done(p, DT_SOUND_CALLED, true);
        p->sound.taken = false;
    } else {
        return;
    }
    sound_tell_system(p);
    sound_buttons(p);
}

static LnvResult sound_open(DtPages *p)
{
    DtSound *s = &p->sound;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvResult r;
    if (s->output != NULL) return LNV_OK;
    if (s->platform == NULL) return LNV_ERR_UNSUPPORTED;
    /* Music: heard although the phone is switched to silent, and behind a locked screen. Only phones know the difference. */
    r = lnv_platform_set_audio_session(s->platform, LNV_AUDIO_SESSION_PLAYBACK);
    if (r != LNV_OK) dt_report_line(p->report, "声音：说明用途：%s", lnv_result_name(r));
    r = lnv_audio_engine_create(p->ctx, &ed, &s->engine);
    if (r != LNV_OK) return r;
    od.on_event = on_audio;
    od.user = p;
    r = lnv_audio_output_open(s->engine, &od, &s->output);
    if (r == LNV_OK) {
        LnvAudioChainInfo info;
        if (lnv_audio_output_chain_info(s->output, &info) == LNV_OK) {
            dt_report_line(p->report, "声音：%u Hz，%u 声道，延迟 %.1f 毫秒", (unsigned)info.device_spec.sample_rate, (unsigned)info.device_spec.channels,
                           (double)(info.device_latency_ns + info.dsp_latency_ns) / 1e6);
        }
        return LNV_OK;
    }
    lnv_audio_engine_destroy(s->engine);
    s->engine = NULL;
    return r;
}

float dt_sound_volume(const DtPages *p)
{
    return p->sound.hushed ? 0.0f : p->sound.loud;
}

static void sound_volume(DtPages *p)
{
    DtSound *s = &p->sound;
    if (s->music != NULL) (void)lnv_media_player_set_volume(s->music, dt_sound_volume(p));
    if (s->film != NULL) (void)lnv_media_player_set_volume(s->film, dt_sound_volume(p));
}

void dt_sound_hush(DtPages *p)
{
    p->sound.hushed = true;
    sound_volume(p);
}

void dt_sound_hush_over(DtPages *p)
{
    p->sound.hushed = false;
    sound_volume(p);
}

/* A finger was on the button. */
static void sound_wanted(DtPages *p)
{
    if (!p->sound.hushed) return;
    p->sound.hushed = false;
    sound_volume(p);
}

static LnvResult sound_player(DtPages *p, LnvMediaSource *source, LnvMediaPlayer **out)
{
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvResult r;
    pd.audio_output = p->sound.output;
    pd.gpu = p->sound.gpu;
    pd.flags = LNV_MEDIA_PLAYER_LOOP;
    r = lnv_media_player_create(p->ctx, &pd, out);
    if (r == LNV_OK) r = lnv_media_player_open(*out, source);
    if (r == LNV_OK) r = lnv_media_player_set_volume(*out, dt_sound_volume(p));
    return r;
}

/* What the system shows of it on the lock screen and in the control centre. */
static void sound_tell_system(DtPages *p)
{
    DtSound *s = &p->sound;
    const uint32_t caps = LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_SEEK;
    LnvMediaTimeline t = lnv_media_timeline_default();
    LnvMediaPosition at;
    if (s->controls == NULL || lnv_media_player_position(s->music, &at) != LNV_OK) return;
    (void)lnv_media_controls_set_state(s->controls, music_plays(p) ? LNV_MEDIA_PLAYBACK_PLAYING : LNV_MEDIA_PLAYBACK_PAUSED, caps);
    t.position_ns = at.content_ns;
    t.duration_ns = at.duration_ns;
    t.sampled_mono_ns = at.host_time_ns;
    (void)lnv_media_controls_set_timeline(s->controls, &t);
}

static void sound_controls(DtPages *p)
{
    DtSound *s = &p->sound;
    LnvMediaControlsDesc cd = lnv_media_controls_desc_default();
    LnvMediaMetadata m = lnv_media_metadata_default();
    static uint8_t cover[64u * 64u * 4u];
    uint32_t i;
    LnvResult r;
    cd.app_id = "org.lunivect.devicetest";
    cd.display_name = "Lunivect Test";
    cd.enable_bg_audio = true;
    r = lnv_media_controls_create(s->platform, s->window, &cd, &s->controls);
    if (r != LNV_OK) {
        dt_report_line(p->report, "声音：锁屏上的控件：%s", lnv_result_name(r));
        s->controls = NULL;
        return;
    }
    for (i = 0u; i < 64u * 64u; ++i) {
        const uint32_t x = i % 64u, y = i / 64u;
        cover[i * 4u] = (uint8_t)(40u + x * 3u);
        cover[i * 4u + 1u] = (uint8_t)(90u + y * 2u);
        cover[i * 4u + 2u] = 230u;
        cover[i * 4u + 3u] = 255u;
    }
    m.title = "Lunivect 测试音乐";
    m.artist = "自己合成的";
    m.track_id = "test-music";
    m.duration_ns = DT_MUSIC_SECONDS * LNV_NS_PER_SEC;
    m.artwork_rgba = cover;
    m.artwork_width = m.artwork_height = 64u;
    (void)lnv_media_controls_set_metadata(s->controls, &m);
}

bool dt_sound_nameless(DtPages *p)
{
    LnvMediaControlsDesc cd = lnv_media_controls_desc_default();
    LnvMediaControls *controls = NULL;
    LnvResult r;
    if (p->sound.controls != NULL || p->sound.platform == NULL) return true;
    cd.app_id = "org.lunivect.devicetest";
    cd.display_name = "";
    r = lnv_media_controls_create(p->sound.platform, p->sound.window, &cd, &controls);
    lnv_media_controls_destroy(controls);
    return r == LNV_OK || r == LNV_ERR_UNSUPPORTED;
}

static LnvResult music_open(DtPages *p)
{
    DtSound *s = &p->sound;
    const LnvAllocator *a = lnv_context_allocator(p->ctx);
    const size_t work_size = (size_t)DT_MUSIC_RATE * DT_MUSIC_SECONDS * sizeof(float);
    float *work;
    LnvResult r = sound_open(p);
    if (r != LNV_OK || s->music != NULL) return r;
    if (p->ticks != NULL) p->ticks(p->user);
    if (s->wav == NULL) {
        s->wav = (uint8_t *)lnv_alloc(a, DT_MUSIC_BYTES, 16u);
        work = (float *)lnv_alloc(a, work_size, 16u);
        if (s->wav != NULL && work != NULL) dt_music_make(s->wav, work);
        else r = LNV_ERR_OUT_OF_MEMORY;
        if (work != NULL) lnv_free(a, work, work_size, 16u);
    }
    if (r == LNV_OK) r = lnv_media_source_open_memory(p->ctx, s->wav, DT_MUSIC_BYTES, NULL, &s->music_source);
    if (r == LNV_OK) r = sound_player(p, s->music_source, &s->music);
    if (r == LNV_OK) sound_controls(p);
    return r;
}

static void music_set(DtPages *p, bool on)
{
    DtSound *s = &p->sound;
    const LnvResult r = on ? lnv_media_player_play(s->music) : lnv_media_player_pause(s->music);
    if (r != LNV_OK) sound_say(p, "不行：%s", lnv_result_name(r));
    else s->music_on = on;
    s->stopped = false;
    sound_tell_system(p);
    sound_buttons(p);
}

void dt_sound_music(DtPages *p)
{
    const LnvResult r = music_open(p);
    if (r != LNV_OK) {
        sound_say(p, "不行：%s", lnv_result_name(r));
        return;
    }
    if (p->sound.film_on) dt_sound_film(p);
    music_set(p, !music_plays(p));
    if (p->sound.music_on) sound_say(p, "在放音乐");
}

void dt_sound_louder(DtPages *p)
{
    DtSound *s = &p->sound;
    s->loud = s->loud >= 0.9f ? 0.15f : s->loud * 1.6f;
    sound_volume(p);
    sound_say(p, "音量 %.0f%%%s", (double)s->loud * 100.0, s->loud == 0.15f ? "（最大以后从头来）" : "");
}

/* ==== The film ================================================================================ */

static void film_play(DtPages *p, bool on)
{
    DtSound *s = &p->sound;
    const LnvResult r = on ? lnv_media_player_play(s->film) : lnv_media_player_pause(s->film);
    if (r != LNV_OK) sound_say(p, "不行：%s", lnv_result_name(r));
    else s->film_on = on;
    dt_film_rest(&s->seen);
    sound_buttons(p);
}

static void on_film_made(LnvUi *ui, void *user)
{
    DtPages *p = (DtPages *)user;
    DtSound *s = &p->sound;
    LnvResult r = s->film_result;
    LNV_UNUSED(ui);
    s->making = false;
    if (r == LNV_OK) r = lnv_media_source_open_fs(p->ctx, NULL, s->film_path, NULL, &s->film_source);
    if (r == LNV_OK) r = sound_player(p, s->film_source, &s->film);
    if (r != LNV_OK) {
        sound_say(p, "短片不行：%s", lnv_result_name(r));
        sound_buttons(p);
        return;
    }
    sound_say(p, "短片录好了，用了 %.0f 毫秒", (double)(lnv_time_now_ns() - s->making_ns) / 1e6);
    film_play(p, true);
}

static void film_thread(void *user)
{
    DtPages *p = (DtPages *)user;
    p->sound.film_result = p->sound.record(p->sound.film_path);
    (void)lnv_ui_post(p->ui, on_film_made, p);
}

void dt_sound_film(DtPages *p)
{
    DtSound *s = &p->sound;
    LnvResult r;
    if (s->making) return;
    if (s->film != NULL) {
        if (!s->film_on && s->music_on) music_set(p, false);
        film_play(p, !s->film_on);
        return;
    }
    r = s->film_path[0] == '\0' || s->record == NULL || s->film_thread != NULL ? LNV_ERR_UNSUPPORTED : LNV_OK;
    if (r == LNV_OK) {
        const LnvResult heard = sound_open(p);
        if (heard != LNV_OK) dt_report_line(p->report, "声音：没有声音，只放画面：%s", lnv_result_name(heard));
        if (s->music_on) music_set(p, false);
        if (p->ticks != NULL) p->ticks(p->user);
        s->making = true;
        s->making_ns = lnv_time_now_ns();
        r = lnv_thread_create(lnv_context_allocator(p->ctx), film_thread, p, "film", &s->film_thread);
        if (r != LNV_OK) s->making = false;
    }
    if (r != LNV_OK) sound_say(p, "短片不行：%s", lnv_result_name(r));
    sound_buttons(p);
}

bool dt_sound_frame(DtPages *p, uint64_t frame, int64_t present_ns)
{
    DtSound *s = &p->sound;
    LnvMediaPresentedFrame f;
    if (s->film == NULL || lnv_media_player_acquire_frame(s->film, present_ns, &f) != LNV_OK) return false;
    if (f.changed && f.has_frame) {
        (void)lnv_video_view_set_frame(p->ui, s->view, &f.yuv, f.display_width, f.display_height);
        s->film_at_ns = f.pts_ns;
        s->pictures += 1u;
        if (s->pictures == 1u) {
            dt_report_line(p->report, "声音：短片：%u × %u，%s，%s", f.display_width, f.display_height, f.zero_copy ? "不经过 CPU" : "经过 CPU",
                           f.yuv.layout == LNV_YUV_LAYOUT_P010 ? "10 位" : "8 位");
            s->film_direct = f.zero_copy;
        }
    }
    if (s->film_on && s->pictures != 0u && p->page == DT_PAGE_SOUND) dt_film_drawn(&s->seen, frame, s->film_at_ns);
    return s->film_on;
}

void dt_sound_shown(DtPages *p, uint64_t frame, int64_t shown_ns) { dt_film_shown(&p->sound.seen, frame, shown_ns); }

void dt_sound_leave(DtPages *p)
{
    dt_film_tell(p->report, &p->sound.seen, "声音：短片");
    dt_film_begin(&p->sound.seen, DT_FILM_PICTURES, DT_FILM_FPS);
}

/* ==== What happens ============================================================================ */

static int64_t music_at(const DtPages *p)
{
    LnvMediaPosition at;
    return p->sound.music != NULL && music_plays(p) && lnv_media_player_position(p->sound.music, &at) == LNV_OK ? at.content_ns : -1;
}

static void sound_errors(DtPages *p, LnvMediaPlayer *player, const char *name)
{
    LnvMediaPlayerEvent ev;
    while (player != NULL && lnv_media_player_poll_event(player, &ev)) {
        if (ev.type == LNV_MEDIA_EVENT_ERROR) sound_say(p, "%s放不下去：%s %s", name, lnv_result_name(ev.error), ev.detail);
        if (ev.type == LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW) dt_report_line(p->report, "声音：%s：没有用硬件解码：%s", name, ev.detail);
    }
}

void dt_sound_tick(DtPages *p, int64_t now_ns)
{
    DtSound *s = &p->sound;
    if (s->output != NULL) (void)lnv_audio_output_poll(s->output);
    sound_errors(p, s->music, "音乐");
    sound_errors(p, s->film, "短片");
    dt_away_look(&s->away, music_at(p), DT_MUSIC_SECONDS * LNV_NS_PER_SEC);
    if (s->controls != NULL && s->music_on && now_ns - s->told_ns >= LNV_NS_PER_SEC) {
        s->told_ns = now_ns;
        sound_tell_system(p);
    }
}

static void on_control(DtPages *p, const LnvMediaControlEventData *c)
{
    DtSound *s = &p->sound;
    if (s->music == NULL || c->controls != s->controls) return;
    if (c->cmd == LNV_MEDIA_CMD_SEEK_TO) {
        dt_away_look(&s->away, music_at(p), DT_MUSIC_SECONDS * LNV_NS_PER_SEC);
        dt_away_jump(&s->away, c->position_ns);
        (void)lnv_media_player_seek(s->music, c->position_ns, LNV_MEDIA_SEEK_EXACT);
        dt_report_line(p->report, "声音：外面的进度条拖到 %.1f 秒", (double)c->position_ns / 1e9);
        sound_tell_system(p);
        return;
    }
    if (c->cmd != LNV_MEDIA_CMD_PLAY && c->cmd != LNV_MEDIA_CMD_PAUSE && c->cmd != LNV_MEDIA_CMD_TOGGLE) return;
    music_set(p, c->cmd == LNV_MEDIA_CMD_TOGGLE ? !music_plays(p) : c->cmd == LNV_MEDIA_CMD_PLAY);
    sound_say(p, "外面的按钮：%s", s->music_on ? "播放" : "暂停");
    if (s->music_on && s->paused_outside) sound_done(p, DT_SOUND_BUTTONS, true);
    s->paused_outside = !s->music_on;
}

void dt_sound_event(DtPages *p, const LnvEvent *ev)
{
    DtSound *s = &p->sound;
    bool good = false;
    switch (ev->type) {
    case LNV_EVENT_MEDIA_CONTROL: on_control(p, &ev->u.media_control); break;
    case LNV_EVENT_DID_ENTER_BACKGROUND:
        if (s->music_on) dt_away_begin(&s->away, ev->timestamp_ns, music_at(p));
        break;
    case LNV_EVENT_WILL_ENTER_FOREGROUND:
        dt_away_look(&s->away, music_at(p), DT_MUSIC_SECONDS * LNV_NS_PER_SEC);
        if (dt_away_end(&s->away, ev->timestamp_ns, &good)) {
            sound_say(p, "离开的 %.0f 秒里，音乐放了 %.0f 秒", (double)(ev->timestamp_ns - s->away.from_ns) / 1e9, (double)s->away.heard_ns / 1e9);
            if (good) sound_done(p, DT_SOUND_LOCKED, true);
        }
        break;
    case LNV_EVENT_AUDIO_INTERRUPTION:
        if (ev->u.audio_interruption.phase == LNV_AUDIO_INTERRUPTION_BEGAN) {
            s->taken = s->music_on || s->film_on;
            if (s->output != NULL) sound_say(p, "系统把声音拿走了");
        } else {
            dt_report_line(p->report, "声音：系统还回来，%s", ev->u.audio_interruption.should_resume ? "说可以接着放" : "没有说接着放");
        }
        break;
    case LNV_EVENT_AUDIO_ROUTE_CHANGED:
        dt_report_line(p->report, "声音：换了出口（%u）", (unsigned)ev->u.audio_route.reason);
        if (ev->u.audio_route.reason != LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE) break;
        if (s->film_on) film_play(p, false);
        if (s->music_on) {
            music_set(p, false);
            sound_say(p, "耳机没了，停下");
            sound_done(p, DT_SOUND_UNPLUGGED, true);
        }
        break;
    default: break;
    }
}

/* ==== Coming and going ======================================================================== */

static void on_music(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    sound_wanted((DtPages *)user);
    dt_sound_music((DtPages *)user);
}

static void on_louder(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    sound_wanted((DtPages *)user);
    dt_sound_louder((DtPages *)user);
}

static void on_film(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    sound_wanted((DtPages *)user);
    dt_sound_film((DtPages *)user);
}

LnvResult dt_sound_register(DtPages *p)
{
    LnvResult r = lnv_ui_register_handler(p->ui, "onMusic", on_music, p);
    if (r == LNV_OK) r = lnv_ui_register_handler(p->ui, "onLouder", on_louder, p);
    return r == LNV_OK ? lnv_ui_register_handler(p->ui, "onFilm", on_film, p) : r;
}

void dt_sound_begin(DtPages *p)
{
    uint32_t i;
    p->sound.loud = 0.15f;
    p->sound.away.last_ns = -1;
    dt_pages_say(p, "snd.said", "");
    for (i = 0u; i < DT_SOUND_DONE_COUNT; ++i) sound_done(p, i, false);
    sound_buttons(p);
}

void dt_sound_computer(DtPages *p)
{
    uint32_t i;
    for (i = 0u; i < DT_SOUND_DONE_COUNT; ++i) sound_done(p, i, p->sound.done[i]);
}

void dt_sound_set(DtPages *p, LnvPlatform *platform, LnvPlatformWindow *window, LnvGpuDevice *gpu, const char *film,
                  LnvResult (*record)(const char *path))
{
    DtSound *s = &p->sound;
    s->record = record;
    s->platform = platform;
    s->window = window;
    s->gpu = gpu;
    dt_film_begin(&s->seen, DT_FILM_PICTURES, DT_FILM_FPS);
    s->view = lnv_ui_find(p->ui, lnv_ui_root(p->ui), "film");
    if (film == NULL || strlen(film) >= sizeof(s->film_path)) s->film_path[0] = '\0';
    else memcpy(s->film_path, film, strlen(film) + 1u);
}

void dt_sound_end(DtPages *p)
{
    DtSound *s = &p->sound;
    if (s->film_thread != NULL) lnv_thread_join(s->film_thread);
    if (s->film != NULL) (void)lnv_video_view_set_frame(p->ui, s->view, NULL, 0u, 0u);
    lnv_media_controls_destroy(s->controls);
    lnv_media_player_destroy(s->music);
    lnv_media_player_destroy(s->film);
    lnv_media_source_destroy(s->music_source);
    lnv_media_source_destroy(s->film_source);
    lnv_audio_output_close(s->output);
    lnv_audio_engine_destroy(s->engine);
    if (s->wav != NULL) lnv_free(lnv_context_allocator(p->ctx), s->wav, DT_MUSIC_BYTES, 16u);
    if (s->film_path[0] != '\0') (void)lnv_fs_remove(s->film_path);
    memset(s, 0, sizeof(*s));
}
