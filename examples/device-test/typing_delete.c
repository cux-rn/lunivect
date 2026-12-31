/*
 * --self-test: the key for deleting takes away as much as it does in a text field of the system's (T7-IOS-01). What is right is not written
 * down here: the texts are deleted in such a field first and then in one of ours, and each press has to leave the same.
 * SPDX-License-Identifier: MIT
 */
#include "typing.h"
#include "lunivect/ui_pro.h"

#include <stdio.h>
#include <string.h>

/* An "a" before each of them: one press too much would show, and it is where to stop. */
static const struct {
    const char *name, *text;
} k_word[] = {
    {"国旗", "a\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3"},
    {"两面国旗", "a\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5"},
    {"三口之家", "a\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7"},
    {"带肤色的手势", "a\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"},
    {"带肤色的职业", "a\xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xF0\x9F\x92\xBB"},
    {"键帽", "a1\xEF\xB8\x8F\xE2\x83\xA3"},
    {"红心", "a\xE2\x9D\xA4\xEF\xB8\x8F"},
    {"英格兰旗", "a\xF0\x9F\x8F\xB4\xF3\xA0\x81\xA7\xF3\xA0\x81\xA2\xF3\xA0\x81\xA5\xF3\xA0\x81\xAE\xF3\xA0\x81\xA7\xF3\xA0\x81\xBF"},
    {"拆开写的 é", "ae\xCC\x81"},
    {"泰文", "a\xE0\xB8\x97\xE0\xB8\xB5\xE0\xB9\x88"},
    {"印地文", "a\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBF"},
    {"阿拉伯文", "a\xD8\xA8\xD9\x8E"},
    {"希伯来文", "a\xD7\xA9\xD7\x81\xD6\xB8"},
    {"韩文", "a\xED\x95\x9C\xEA\xB8\x80"},
    {"拆开写的韩文", "a\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB"},
    {"普通汉字", "a\xE4\xBD\xA0\xE5\xA5\xBD"},
};
#define WORDS LNV_ARRAY_COUNT(k_word)
#define PRESSES 10u
#define ROOM 64u
#define PATIENCE_NS (3000 * LNV_NS_PER_MS)      /* until something has come of a press; a press that takes nothing away costs that */
#define CALM 4u                                 /* looks after it with the same text: the keyboard may do it in two steps */

enum { SYSTEM_OPENS, SYSTEM, OURS_OPENS, OURS, OVER };

static struct {
    uint32_t phase;
    bool set, pressed;
    uint32_t word, press, calm;
    int64_t since_ns;
    char was[ROOM];
    char left[WORDS][PRESSES][ROOM];
    uint32_t presses[WORDS];
    bool wrong, told;
} g_delete;

static void next_phase(void)
{
    g_delete.phase += 1u;
    g_delete.word = g_delete.press = g_delete.calm = 0u;
    g_delete.set = g_delete.pressed = g_delete.wrong = false;
    g_delete.since_ns = lnv_time_now_ns();
}

/* What the keyboard reads, or something that no text is. */
static void read_text(DtPages *p, char *out)
{
    LnvStrBuf s;
    lnv_strbuf_init(&s, lnv_context_allocator(p->ctx));
    if (dt_device_typed(&s) != LNV_OK || s.len >= ROOM || snprintf(out, ROOM, "%s", lnv_strbuf_cstr(&s)) < 0) (void)snprintf(out, ROOM, "?");
    lnv_strbuf_destroy(&s);
}

static void set_text(DtPages *p, const char *text)
{
    LnvTextRange end;
    end.start_byte = end.end_byte = (uint32_t)strlen(text);
    if (g_delete.phase == SYSTEM) {
        (void)dt_device_plain_set(text);
        return;
    }
    (void)lnv_node_set_string(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_TEXT, text);
    (void)lnv_text_field_set_selection(p->ui, p->field[DT_FIELD_ENGLISH], end);
}

void dt_press_delete(DtPages *p)
{
    if (dt_device_type(DT_TYPE_PRESS_DELETE, "", lnv_vec2(0.0f, 0.0f)) != LNV_ERR_UNSUPPORTED) return;
    if (!g_delete.told) {
        g_delete.told = true;
        dt_report_line(p->report, "打字：这里按不到键盘上的删除键，直接叫 deleteBackward；键盘自己先选了什么，查不出来");
    }
    (void)dt_device_type(DT_TYPE_DELETE, "", lnv_vec2(0.0f, 0.0f));
}

/* One press is over, and `now` is left. */
static void pressed(DtPages *p, const char *now, void (*expect)(bool good, const char *what))
{
    const uint32_t w = g_delete.word, i = g_delete.press;
    char what[96];
    bool over;
    if (g_delete.phase == SYSTEM) {
        memcpy(g_delete.left[w][i], now, ROOM);
        g_delete.presses[w] = i + 1u;
        over = strlen(now) <= 1u || i + 1u == PRESSES;
    } else {
        const char *want = g_delete.left[w][i];
        const char *is = lnv_node_get_string(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_TEXT, NULL);
        if (strcmp(now, want) != 0 || strcmp(is != NULL ? is : "", want) != 0) {
            dt_report_line(p->report, "打字：删“%s”，第 %u 下：键盘读到 %u 个字节，框里 %u 个，系统的框剩 %u 个", k_word[w].name, i + 1u, (unsigned)strlen(now),
                           is != NULL ? (unsigned)strlen(is) : 0u, (unsigned)strlen(want));
            g_delete.wrong = true;
        }
        over = g_delete.wrong || i + 1u == g_delete.presses[w];
        if (over) {
            (void)snprintf(what, sizeof(what), "删“%s”，每一下和系统的框一样（%u 下）", k_word[w].name, g_delete.presses[w]);
            expect(!g_delete.wrong, what);
            g_delete.wrong = false;
        }
    }
    g_delete.press = over ? 0u : i + 1u;
    g_delete.word += over ? 1u : 0u;
    g_delete.set = !over;
    if (g_delete.word == WORDS) next_phase();
}

bool dt_delete_frame(DtPages *p, const LnvPlatformWindow *window, void (*expect)(bool good, const char *what))
{
    char now[ROOM];
    const int64_t took = lnv_time_now_ns() - g_delete.since_ns;
    LnvNode none;
    LnvResult r;
    none.id = 0u;
    switch (g_delete.phase) {
    case SYSTEM_OPENS:
        if (!g_delete.set) {
            r = dt_device_plain_begin(window);
            if (r == LNV_ERR_UNSUPPORTED) return false;
            expect(r == LNV_OK, "有一个系统的输入框可以对照");
            if (r != LNV_OK) return false;
            g_delete.set = true;
            g_delete.since_ns = lnv_time_now_ns();
        } else if (took > PATIENCE_NS / 2) {                        /* the keyboard comes */
            next_phase();
        }
        return true;
    case OURS_OPENS:
        if (!g_delete.set) {
            dt_device_plain_end();
            (void)lnv_node_focus(p->ui, p->field[DT_FIELD_ENGLISH], LNV_FOCUS_POINTER);
            g_delete.set = true;
        } else if (took > PATIENCE_NS / 2) {
            next_phase();
        }
        return true;
    case OVER:
        (void)lnv_node_set_string(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_TEXT, "");
        (void)lnv_node_focus(p->ui, none, LNV_FOCUS_PROGRAM);
        return false;
    default: break;
    }
    if (!g_delete.set) {
        set_text(p, k_word[g_delete.word].text);
        (void)snprintf(g_delete.was, sizeof(g_delete.was), "%s", k_word[g_delete.word].text);
        g_delete.set = true;
        g_delete.pressed = false;
        g_delete.calm = 0u;
        g_delete.since_ns = lnv_time_now_ns();
        return true;
    }
    read_text(p, now);
    if (!g_delete.pressed) {                                        /* the keyboard knows what is there */
        g_delete.calm = strcmp(now, g_delete.was) == 0 ? g_delete.calm + 1u : 0u;
        if (g_delete.calm < CALM && took < PATIENCE_NS) return true;
        g_delete.pressed = true;
        g_delete.calm = 0u;
        g_delete.since_ns = lnv_time_now_ns();
        dt_press_delete(p);
        return true;
    }
    if (strcmp(now, g_delete.was) != 0) {
        memcpy(g_delete.was, now, sizeof(g_delete.was));
        g_delete.calm = 1u;
    } else if (g_delete.calm != 0u) {
        g_delete.calm += 1u;
    }
    if (g_delete.calm < CALM && took < PATIENCE_NS) return true;
    g_delete.pressed = false;
    g_delete.calm = CALM - 1u;                                      /* one more look, and the next press */
    pressed(p, now, expect);
    return true;
}
