/*
 * --self-test: the page for those who listen (T7-A11Y-01). There is no VoiceOver in a simulator: the window is asked what that would ask it.
 * What is not looked at: how it sounds.
 * SPDX-License-Identifier: MIT
 */
#include "voice.h"

#include <stdio.h>
#include <string.h>

DtSystemStep dt_voice_step(DtPages *p, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what))
{
    const LnvPlatformWindow *w = p->sys.window;
    const LnvNode none = {0u};
    DtVoice *v = &p->voice;
    DtSystemStep s;
    char song[48];
    uint32_t places = 0u, nameless = 0u, i;
    memset(&s, 0, sizeof(s));
    s.wait_ms = 400u;
    switch (step) {
    case 0u:
        if (dt_device_hear(w, DT_HEAR_ALL, NULL, &places, &nameless) != LNV_OK) {
            dt_report_line(p->report, "自检：这个系统上还没有读屏");
            s.done = true;
            break;
        }
        dt_report_line(p->report, "自检：读屏在这一页停 %u 处，没有名字的 %u 处", places, nameless);
        expect(places >= 15u && nameless == 0u, "这一页读屏念得到，都有名字");
        expect(dt_device_hear(w, DT_HEAR_PRESS, "灯", NULL, NULL) == LNV_OK && v->done[DT_VOICE_LAMP], "读屏打开开关");
        for (i = 0u; i < 4u; ++i) (void)dt_device_hear(w, DT_HEAR_MORE, "亮度", NULL, NULL);
        expect(v->done[DT_VOICE_BRIGHT], "读屏调滑杆");
        break;
    case 1u:
        (void)snprintf(song, sizeof(song), "第 %u 首", DT_VOICE_SONG_WANTED);
        if (dt_device_hear(w, DT_HEAR_PRESS, song, NULL, NULL) != LNV_OK && waited_ms < 20000u) {
            (void)dt_device_hear(w, DT_HEAR_PAGE, "歌单", NULL, NULL);
            s.stay = true;
            break;
        }
        expect(v->done[DT_VOICE_SONG], "读屏在列表里翻到第 30 行，选中它");
        s.shot = "voice";
        break;
    case 2u:
        expect(dt_device_hear(w, DT_HEAR_EDITED, "名字", NULL, NULL) == LNV_ERR_PRECONDITION, "没有在打字时，框是一个普通的元素");
        expect(lnv_node_focus(p->ui, v->name, LNV_FOCUS_POINTER) == LNV_OK, "框得到焦点");
        s.wait_ms = 1500u;                                     /* the keyboard comes */
        break;
    case 3u:
        expect(dt_device_hear(w, DT_HEAR_EDITED, "名字", NULL, NULL) == LNV_OK, "在打字时，读屏拿到的是系统在编辑的那一个");
        expect(dt_device_type(DT_TYPE_INSERT, "hello", lnv_vec2(0.0f, 0.0f)) == LNV_OK, "打字");
        break;
    case 4u:
        expect(v->done[DT_VOICE_NAME], "打的字到了");
        (void)lnv_node_focus(p->ui, none, LNV_FOCUS_PROGRAM);
        s.wait_ms = 1000u;
        break;
    case 5u:
        expect(dt_device_hear(w, DT_HEAR_EDITED, "名字", NULL, NULL) == LNV_ERR_PRECONDITION, "打完以后又是普通的元素");
        expect(dt_device_hear(w, DT_HEAR_PRESS, "打开对话框", NULL, NULL) == LNV_OK, "读屏按按钮");
        s.wait_ms = 800u;
        break;
    case 6u:
        expect(dt_device_hear(w, DT_HEAR_ALL, NULL, &places, &nameless) == LNV_OK && places >= 2u && places <= 4u && nameless == 0u, "对话框开着时只念得到它里面的");
        expect(dt_device_hear(w, DT_HEAR_BACK, NULL, NULL, NULL) == LNV_OK, "两根手指画 Z");
        s.wait_ms = 800u;
        break;
    case 7u:
        expect(v->done[DT_VOICE_DIALOG], "对话框关了");
        expect(dt_device_hear(w, DT_HEAR_ALL, NULL, &places, &nameless) == LNV_OK && places >= 15u, "又念得到整页");
        break;
    default: s.done = true; break;
    }
    return s;
}
