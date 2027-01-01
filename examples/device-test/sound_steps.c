/*
 * --self-test: the page for sound, with nobody there (T7-IOS-01). What is not looked at: whether anything is heard, and in time.
 * SPDX-License-Identifier: MIT
 */
#include "sound.h"

#include <string.h>

/* Where the music is, in milliseconds. */
static int64_t at_ms(const DtPages *p)
{
    LnvMediaPosition at;
    return p->sound.music != NULL && lnv_media_player_position(p->sound.music, &at) == LNV_OK ? at.content_ns / LNV_NS_PER_MS : -1;
}

/* What the system would show on the lock screen. */
static bool shown(DtPages *p, bool moves)
{
    LnvStrBuf title;
    bool now = false, good;
    lnv_strbuf_init(&title, lnv_context_allocator(p->ctx));
    good = dt_device_playing(&title, &now) == LNV_OK && strcmp(lnv_strbuf_cstr(&title), "Lunivect 测试音乐") == 0 && now == moves;
    lnv_strbuf_destroy(&title);
    return good;
}

/* Where the graphics card cannot have the pictures of the decoder, as with OpenGL: known before. */
static bool by_cpu(const DtPages *p)
{
    LnvGpuCaps caps = lnv_gpu_caps_init();
    return p->sound.gpu != NULL && lnv_gpu_device_caps(p->sound.gpu, &caps) == LNV_OK && !caps.external_texture_nv12;
}

DtSystemStep dt_sound_step(DtPages *p, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what))
{
    static int64_t before;
    static bool more;
    DtSystemStep s;
    const DtSound *d = &p->sound;
    memset(&s, 0, sizeof(s));
    s.wait_ms = 800u;
    if (step >= 1u && step <= 15u && d->music == NULL) return s;          /* no sound here: only the film */
    if (step >= 2u && step <= 14u && p->computer) {                       /* nobody calls a computer, and it has no lock screen with buttons */
        s.wait_ms = 1u;
        return s;
    }
    switch (step) {
    case 0u:
        expect(dt_sound_nameless(p), "没有名字的播放控制也建得出来");       /* and the program goes on */
        dt_sound_music(p);
        expect(dt_sound_volume(p) == 0.0f, "没有人按，就不出声");
        if (d->music == NULL) dt_report_line(p->report, "自检：这里没有能出声的设备，音乐没有试");
        s.wait_ms = 2000u;
        break;
    case 1u:
        if (!dt_step_wait(&s, at_ms(p) > 500 && shown(p, true), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(at_ms(p) > 500, "音乐在放");
        expect(shown(p, true), p->computer ? "系统知道在放什么，在走" : "锁屏上有它的名字，在走");
        if (!p->computer) expect(dt_device_sound(DT_CALL_BEGINS) == LNV_OK, "来电话");
        break;
    case 2u:
        if (!dt_step_wait(&s, d->stopped && shown(p, false), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(d->music_on && d->stopped && shown(p, false), "来电话时停下，锁屏上也是");
        before = at_ms(p);
        break;
    case 3u:
        expect(at_ms(p) == before, "停着的时候不往前走");
        expect(dt_device_sound(DT_CALL_OVER) == LNV_OK, "电话打完");
        s.wait_ms = 1500u;
        break;
    case 4u:
        if (!dt_step_wait(&s, !d->stopped && shown(p, true) && at_ms(p) > before, waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(!d->stopped && d->done[DT_SOUND_CALLED] && shown(p, true) && at_ms(p) > before, "电话打完自己接着放");
        expect(dt_device_sound(DT_UNPLUGGED) == LNV_OK, "拔耳机");
        break;
    case 5u:
        if (!dt_step_wait(&s, !d->music_on && shown(p, false), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(!d->music_on && d->done[DT_SOUND_UNPLUGGED] && shown(p, false), "拔掉耳机就停，不自己接着放");
        break;
    case 6u:                                                   /* the buttons there, and the other two ways to lose the sound */
        dt_sound_music(p);
        s.wait_ms = 1000u;
        break;
    case 7u:
        if (!dt_step_wait(&s, shown(p, true), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(shown(p, true), "拔掉以后还可以再放");
        more = dt_device_sound(DT_PRESS_PAUSE) == LNV_OK;
        if (!more) dt_report_line(p->report, "自检：锁屏上的按钮和别的播放器，在这里不能装出来");
        break;
    case 8u:
        if (!more || !dt_step_wait(&s, !d->music_on && shown(p, false), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(!d->music_on && shown(p, false), "锁屏上按暂停");
        expect(dt_device_sound(DT_PRESS_PLAY) == LNV_OK, "锁屏上按得到");
        break;
    case 9u:
        if (!more || !dt_step_wait(&s, d->music_on && shown(p, true), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(d->music_on && shown(p, true), "锁屏上按播放");
        before = at_ms(p);
        expect(dt_device_sound(DT_OTHER_VOICE) == LNV_OK, "别的程序说一句话");
        s.wait_ms = 1500u;
        break;
    case 10u:
        if (!more) break;
        expect(!d->stopped && shown(p, true) && at_ms(p) != before, "别人说一句话的时候不停");
        (void)dt_device_sound(DT_CALL_OVER);
        expect(dt_device_sound(DT_OTHER_PLAYER) == LNV_OK, "别的播放器开始放");
        break;
    case 11u:
        if (!more || !dt_step_wait(&s, d->stopped && shown(p, false), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(d->stopped && shown(p, false), "别的播放器一放就停");
        before = at_ms(p);
        (void)dt_device_sound(DT_CALL_OVER);
        s.wait_ms = 2000u;
        break;
    case 12u:
        if (!more) break;
        expect(d->stopped && shown(p, false) && at_ms(p) == before, "它不放了，也不自己接着放");
        dt_sound_music(p);
        break;
    case 13u:
        if (!dt_step_wait(&s, shown(p, true), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(shown(p, true), "再按播放，又放");
        if (!more) break;
        expect(lnv_platform_set_audio_session(d->platform, LNV_AUDIO_SESSION_AMBIENT) == LNV_OK, "放着的时候换成不打断别人");
        expect(lnv_platform_set_audio_session(d->platform, LNV_AUDIO_SESSION_PLAYBACK) == LNV_OK, "再换回来");
        expect(dt_device_sound(DT_CALL_BEGINS) == LNV_OK, "又来电话");
        break;
    case 14u:
        if (!more || !dt_step_wait(&s, d->stopped && shown(p, false), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(d->stopped && shown(p, false), "换回来以后，来电话一样停");
        (void)dt_device_sound(DT_CALL_OVER);
        break;
    case 15u:
        if (!dt_step_wait(&s, shown(p, true), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(shown(p, true), p->computer ? "还在放" : "打完又放");
        dt_sound_music(p);
        break;
    case 16u:
        dt_sound_film(p);
        s.wait_ms = 200u;
        break;
    case 17u:
        s.stay = d->making && waited_ms < 240000u;             /* a phone takes a second or two; a simulator has taken 50 */
        s.wait_ms = 200u;
        if (!s.stay) expect(d->film != NULL && d->film_on, "录了一段短片");
        break;
    case 18u:
        s.stay = d->pictures < 20u && waited_ms < 60000u;       /* a machine that has to share may need a while for the first one */
        s.wait_ms = 200u;
        if (s.stay) break;
        dt_report_line(p->report, "自检：%u 毫秒里换了 %u 张画面", waited_ms, d->pictures);
        expect(d->pictures >= 20u, "短片在动");
        if (by_cpu(p)) dt_report_line(p->report, "自检：这里的显卡接口拿不到解码器的画面，由 CPU 抄（RFC-0019）");
        else expect(d->film_direct, "画面不经过 CPU");
        s.shot = "sound";
        break;
    case 19u:
        dt_film_begin(&p->sound.seen, DT_FILM_PICTURES, DT_FILM_FPS);      /* not the frame that was slow because of the picture */
        s.wait_ms = DT_FILM_LOOK_MS;
        break;
    case 20u:
        s.wait_ms = DT_FILM_LOOK_MS;
        s.stay = dt_film_again(&p->sound.seen, waited_ms / DT_FILM_LOOK_MS);
        if (s.stay) break;
        dt_film_tell(p->report, &p->sound.seen, "自检：短片");
        if (by_cpu(p)) expect(p->sound.seen.missed <= 2u, "短片由 CPU 抄，漏了不超过两张");      /* now and then one is late */
        else if (!p->simulated) expect(dt_film_whole(&p->sound.seen), "短片每一张都看得见");
        s.wait_ms = 100u;
        break;
    case 21u:                                                  /* and with music into the background */
        dt_sound_film(p);
        if (d->music != NULL && !p->computer) dt_sound_music(p);
        break;
    default:
        expect(!d->film_on && (d->music == NULL || d->music_on != p->computer), p->computer ? "短片停" : "短片停，音乐放");
        s.done = true;
        break;
    }
    return s;
}
