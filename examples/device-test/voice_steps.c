/*
 * --self-test: the page for those who listen (T7-A11Y-01). There is no VoiceOver in a simulator: the window is asked what that would ask it.
 * What is not looked at: how it sounds.
 * SPDX-License-Identifier: MIT
 */
#include "voice.h"

#include <stdio.h>
#include <string.h>

#define DT_VOICE_PATIENCE_MS 10000u         /* a simulator on a machine that others use too */

/* Not yet: the step comes again soon. */
static bool wait_for(DtSystemStep *s, bool so, uint32_t waited_ms)
{
    if (so || waited_ms >= DT_VOICE_PATIENCE_MS) return true;
    s->stay = true;
    s->wait_ms = 200u;
    return false;
}

static uint32_t places_now(const DtReader *r, const LnvPlatformWindow *w, uint32_t *nameless)
{
    uint32_t places = 0u;
    return r->hear(w, DT_HEAR_ALL, NULL, &places, nameless) == LNV_OK ? places : 0u;
}

DtSystemStep dt_voice_step(DtPages *p, const DtReader *r, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what))
{
    const LnvPlatformWindow *w = p->sys.window;
    const LnvNode none = {0u};
    DtVoice *v = &p->voice;
    DtSystemStep s;
    char song[48];
    uint32_t places = 0u, nameless = 0u, i;
    LnvResult edited;
    memset(&s, 0, sizeof(s));
    s.wait_ms = 400u;
    switch (step) {
    case 0u:
        if (r->hear(w, DT_HEAR_ALL, NULL, &places, &nameless) != LNV_OK) {
            dt_report_line(p->report, "自检：这个系统上还没有读屏");
            s.done = true;
            break;
        }
        dt_report_line(p->report, "自检：读屏在这一页停 %u 处，没有名字的 %u 处", places, nameless);
        expect(places >= 15u && nameless == 0u, "这一页读屏念得到，都有名字");
        expect(r->hear(w, DT_HEAR_PRESS, "灯", NULL, NULL) == LNV_OK && v->done[DT_VOICE_LAMP], "读屏打开开关");
        for (i = 0u; i < 4u; ++i) (void)r->hear(w, DT_HEAR_MORE, "亮度", NULL, NULL);
        expect(v->done[DT_VOICE_BRIGHT], "读屏调滑杆");
        break;
    case 1u:
        (void)snprintf(song, sizeof(song), "第 %u 首", DT_VOICE_SONG_WANTED);
        if (r->hear(w, DT_HEAR_PRESS, song, NULL, NULL) != LNV_OK && waited_ms < 2u * DT_VOICE_PATIENCE_MS) {
            (void)r->hear(w, DT_HEAR_PAGE, "歌单", NULL, NULL);
            s.stay = true;
            break;
        }
        expect(v->done[DT_VOICE_SONG], "读屏在列表里翻到第 30 行，选中它");
        s.shot = "voice";
        break;
    case 2u:
        expect(r->hear(w, DT_HEAR_EDITED, "名字", NULL, NULL) == LNV_ERR_PRECONDITION, "没有在打字时，框是一个普通的元素");
        expect(lnv_node_focus(p->ui, v->name, LNV_FOCUS_POINTER) == LNV_OK, "框得到焦点");
        break;
    case 3u:
        edited = r->hear(w, DT_HEAR_EDITED, "名字", NULL, NULL);
        if (!wait_for(&s, edited == LNV_OK, waited_ms)) break;                     /* the keyboard comes */
        expect(edited == LNV_OK, "在打字时，读屏拿到的是系统在编辑的那一个");
        expect(r->type(DT_TYPE_INSERT, "hello", lnv_vec2(0.0f, 0.0f)) == LNV_OK, "打字");
        break;
    case 4u:
        if (!wait_for(&s, v->done[DT_VOICE_NAME], waited_ms)) break;
        expect(v->done[DT_VOICE_NAME], "打的字到了");
        (void)lnv_node_focus(p->ui, none, LNV_FOCUS_PROGRAM);
        break;
    case 5u:
        edited = r->hear(w, DT_HEAR_EDITED, "名字", NULL, NULL);
        if (!wait_for(&s, edited == LNV_ERR_PRECONDITION, waited_ms)) break;       /* it goes */
        expect(edited == LNV_ERR_PRECONDITION, "打完以后又是普通的元素");
        expect(r->hear(w, DT_HEAR_PRESS, "打开对话框", NULL, NULL) == LNV_OK, "读屏按按钮");
        break;
    case 6u:
        places = places_now(r, w, &nameless);
        if (!wait_for(&s, places >= 2u && places <= 4u, waited_ms)) break;
        expect(places >= 2u && places <= 4u && nameless == 0u, "对话框开着时只念得到它里面的");
        expect(r->hear(w, DT_HEAR_BACK, NULL, NULL, NULL) == LNV_OK, "两根手指画 Z");
        break;
    case 7u:
        places = places_now(r, w, &nameless);
        if (!wait_for(&s, v->done[DT_VOICE_DIALOG] && places >= 15u, waited_ms)) break;
        expect(v->done[DT_VOICE_DIALOG], "对话框关了");
        expect(places >= 15u, "又念得到整页");
        break;
    default: s.done = true; break;
    }
    return s;
}
