/*
 * --self-test: what the system's keyboard and its input methods do on the page where things are typed (T7-IOS-01), and whether it comes
 * out right.
 * SPDX-License-Identifier: MIT
 */
#include "typing.h"
#include "lunivect/ui_pro.h"

#include <string.h>

static bool dt_is(const DtPages *p, uint32_t field, const char *want)
{
    char buf[256];
    return strcmp(dt_typing_text(p, field, buf, sizeof(buf)), want) == 0;
}

/* What the keyboard reads is this. */
static bool dt_reads(const DtPages *p, const char *want)
{
    LnvStrBuf s;
    bool same;
    lnv_strbuf_init(&s, lnv_context_allocator(p->ctx));
    same = dt_device_typed(&s) == LNV_OK && strcmp(lnv_strbuf_cstr(&s), want) == 0;
    lnv_strbuf_destroy(&s);
    return same;
}

static void dt_type(DtTypeWhat what, const char *text) { (void)dt_device_type(what, text, lnv_vec2(0.0f, 0.0f)); }

static void dt_go_to(DtPages *p, uint32_t field)
{
    LnvTextRange end;
    char buf[256];
    end.start_byte = end.end_byte = (uint32_t)strlen(dt_typing_text(p, field, buf, sizeof(buf)));
    (void)lnv_node_focus(p->ui, p->field[field], LNV_FOCUS_POINTER);
    if (field == DT_FIELD_LINES) (void)lnv_text_area_set_selection(p->ui, p->field[field], end);
    else (void)lnv_text_field_set_selection(p->ui, p->field[field], end);
}

/* The application puts `text` into the field for English, with the caret behind `caret` bytes of it, and does not wait for the keyboard. */
static void dt_put(DtPages *p, const char *text, uint32_t caret)
{
    LnvTextRange at;
    at.start_byte = at.end_byte = caret;
    (void)lnv_node_set_string(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_TEXT, text);
    (void)lnv_text_field_set_selection(p->ui, p->field[DT_FIELD_ENGLISH], at);
}

/* The field for English and the keyboard both have `want`. */
static bool dt_both(DtPages *p, const char *want)
{
    char buf[256];
    const bool good = dt_is(p, DT_FIELD_ENGLISH, want) && dt_reads(p, want);
    if (!good) dt_report_line(p->report, "打字：框里是“%s”，应该是“%s”", dt_typing_text(p, DT_FIELD_ENGLISH, buf, sizeof(buf)), want);
    return good;
}

/* The caret is behind `bytes` of the text in several lines; the finger goes on to `x`. */
static void dt_drag_back(DtPages *p, uint32_t bytes, const char *what, float x, void (*expect)(bool good, const char *what))
{
    LnvTextRange at;
    memset(&at, 0, sizeof(at));
    (void)lnv_text_area_get_selection(p->ui, p->field[DT_FIELD_LINES], &at);
    if (at.start_byte != bytes || at.end_byte != bytes) dt_report_line(p->report, "打字：光标在第 %u 个字节，应该是 %u", at.end_byte, bytes);
    expect(at.start_byte == bytes && at.end_byte == bytes, what);
    (void)dt_device_type(DT_TYPE_DRAG_TO, "", lnv_vec2(x, 380.0f));
}

DtTypingStep dt_typing_step(DtPages *p, uint32_t step, float covered, void (*expect)(bool good, const char *what))
{
    DtTypingStep s;
    s.wait_ms = 150u;
    s.shot = NULL;
    s.until_covered = false;
    s.skip = 0u;
    s.done = false;
    switch (step) {
    case 0u:
        dt_go_to(p, DT_FIELD_CHINESE);
        s.until_covered = true;
        break;
    case 1u:
        /* The simulator may believe there is a keyboard on the Mac, and shows none then. */
        dt_report_line(p->report, "键盘盖住了窗口下面 %.0f，路上报了 %u 个高度", (double)covered, p->cover_steps);
        expect(dt_reads(p, ""), "键盘读到的字和框里一样（空的）");
        dt_type(DT_TYPE_MARK, "n");
        dt_type(DT_TYPE_MARK, "ni");
        dt_type(DT_TYPE_MARK, "ni hao");
        break;
    case 2u:
        expect(dt_reads(p, "ni hao"), "拼音在框里，还没有上屏");
        s.shot = "typing";
        break;
    case 3u:
        dt_type(DT_TYPE_INSERT, "你好");
        dt_type(DT_TYPE_INSERT, "，");
        dt_type(DT_TYPE_MARK, "shijie");
        dt_type(DT_TYPE_MARK, "世界");
        dt_type(DT_TYPE_UNMARK, "");
        break;
    case 4u:
        expect(dt_is(p, DT_FIELD_CHINESE, "你好，世界") && dt_reads(p, "你好，世界"), "拼音上屏");
        expect(p->typed[DT_FIELD_CHINESE], "页面自己也说对");
        dt_type(DT_TYPE_INSERT, "\n");
        break;
    case 5u:
        expect(lnv_ui_focused(p->ui).id == p->field[DT_FIELD_ENGLISH].id, "回车写着“下一项”，就到下一个框");
        expect(dt_reads(p, ""), "键盘跟着换了框");
        /* A Korean syllable has no marked text: it is taken back and typed again with one part more. */
        dt_type(DT_TYPE_INSERT, "ㅎ");
        dt_type(DT_TYPE_DELETE, "");
        dt_type(DT_TYPE_INSERT, "하");
        dt_type(DT_TYPE_DELETE, "");
        dt_type(DT_TYPE_INSERT, "한");
        break;
    case 6u:
        expect(dt_is(p, DT_FIELD_ENGLISH, "한") && dt_reads(p, "한"), "韩文拼在一起");
        (void)lnv_node_set_string(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_TEXT, "Helo");
        break;
    case 7u:
        expect(dt_reads(p, "Helo"), "程序改了字，键盘也知道");
        dt_type(DT_TYPE_REPLACE, "Hello");                   /* what autocorrection does */
        dt_type(DT_TYPE_INSERT, " ");
        dt_type(DT_TYPE_INSERT, "there");
        break;
    case 8u:
        expect(dt_is(p, DT_FIELD_ENGLISH, "Hello there"), "自动更正和连着打");
        dt_go_to(p, DT_FIELD_PASSWORD);
        break;
    case 9u:
        dt_type(DT_TYPE_INSERT, "abc");
        dt_type(DT_TYPE_INSERT, "123");
        break;
    case 10u:
        expect(dt_is(p, DT_FIELD_PASSWORD, "abc123"), "密码打对");
        expect(dt_reads(p, dt_device_keeps_typed() ? "abc123" : "******"), "密码框里，键盘最多知道它自己打的");
        (void)lnv_node_set_string(p->ui, p->field[DT_FIELD_EMOJI], LNV_PROP_TEXT, dt_typing_left(0u));
        dt_go_to(p, DT_FIELD_EMOJI);
        break;
    case 11u:
    case 12u:
    case 13u:
    case 14u:
        expect(dt_reads(p, dt_typing_left(step - 11u)), "表情没有删成半个");
        dt_press_delete(p);
        s.wait_ms = 700u;                                      /* the keyboard does it when it has the time */
        break;
    case 15u:
        expect(dt_is(p, DT_FIELD_EMOJI, "A") && !p->broken_emoji, "四个表情按四下删完");
        dt_go_to(p, DT_FIELD_LINES);
        break;
    case 16u:
        dt_type(DT_TYPE_INSERT, "第一行");
        dt_type(DT_TYPE_INSERT, "\n");
        dt_type(DT_TYPE_INSERT, "第二行");
        break;
    case 17u:
        expect(dt_is(p, DT_FIELD_LINES, "第一行\n第二行"), "多行里回车是换行");
        if (dt_device_type(DT_TYPE_DRAG_BEGIN, "", lnv_vec2(200.0f, 400.0f)) == LNV_ERR_UNSUPPORTED) {     /* its keyboards have no such thing */
            s.shot = "typed";
            s.skip = 5u;
            break;
        }
        (void)dt_device_type(DT_TYPE_DRAG_TO, "", lnv_vec2(200.0f, 380.0f));      /* a line up */
        s.wait_ms = 600u;
        break;
    case 18u: {
        LnvTextRange at;
        memset(&at, 0, sizeof(at));
        (void)lnv_text_area_get_selection(p->ui, p->field[DT_FIELD_LINES], &at);
        expect(at.end_byte > 0u && at.end_byte <= 9u, "按住空格往上拖，光标到上一行");
        (void)dt_device_type(DT_TYPE_DRAG_TO, "", lnv_vec2(20.0f, 380.0f));       /* and to its beginning, no further */
        s.wait_ms = 600u;
        break;
    }
    case 19u: {
        LnvTextRange at;
        memset(&at, 0, sizeof(at));
        (void)lnv_text_area_get_selection(p->ui, p->field[DT_FIELD_LINES], &at);
        expect(at.end_byte == 0u, "往左拖到行首");
        (void)dt_device_type(DT_TYPE_DRAG_TO, "", lnv_vec2(-180.0f, 380.0f));     /* the finger goes on, the caret cannot */
        s.wait_ms = 600u;
        break;
    }
    case 20u:                                                  /* back: from where the finger is, not from where the caret stopped */
        dt_drag_back(p, 0u, "拖出头，光标停在行首", -162.0f, expect);
        s.wait_ms = 600u;
        break;
    case 21u:
        dt_drag_back(p, 3u, "往回拖一个字，光标马上跟着走一个字", -128.0f, expect);
        s.wait_ms = 600u;
        break;
    case 22u:
        dt_drag_back(p, 9u, "往回拖三个字，走三个字", -128.0f, expect);
        (void)dt_device_type(DT_TYPE_DRAG_END, "", lnv_vec2(-128.0f, 380.0f));
        s.shot = "typed";
        break;
    /* A chat clears its field after sending, and its user types on: the keyboard may not have heard of it yet (KI-2296). */
    case 23u:
        dt_go_to(p, DT_FIELD_ENGLISH);
        dt_put(p, "sent", 4u);
        s.wait_ms = 400u;
        break;
    case 24u:
        dt_type(DT_TYPE_INSERT, "a");
        dt_put(p, "", 0u);
        dt_type(DT_TYPE_INSERT, "b");
        dt_type(DT_TYPE_INSERT, "c");
        s.wait_ms = 400u;
        break;
    case 25u:
        expect(dt_both(p, "abc"), "发送后清空，接着打的三个字母一个不丢");
        dt_put(p, "", 0u);
        dt_type(DT_TYPE_INSERT, "d");
        dt_type(DT_TYPE_INSERT, "e");
        dt_type(DT_TYPE_INSERT, "f");
        s.wait_ms = 400u;
        break;
    case 26u:
        expect(dt_both(p, "def"), "再清空一次，也不丢");
        dt_put(p, "", 0u);
        dt_type(DT_TYPE_DELETE, "");
        s.wait_ms = 400u;
        break;
    case 27u:
        expect(dt_both(p, ""), "清空后按一下删除，什么也不动");
        dt_put(p, "before", 6u);
        s.wait_ms = 400u;
        break;
    case 28u:
        dt_put(p, "()", 1u);
        dt_type(DT_TYPE_INSERT, "x");
        dt_type(DT_TYPE_INSERT, "y");
        s.wait_ms = 400u;
        break;
    case 29u:
        expect(dt_both(p, "(xy)"), "换成别的字，新打的字在光标那里");
        dt_put(p, "Hello there", 11u);                         /* what the page wants to see there */
        dt_go_to(p, DT_FIELD_PASSWORD);
        break;
    case 30u: {
        LnvNode none;
        expect(dt_is(p, DT_FIELD_PASSWORD, "abc123") && dt_reads(p, "******"), "回到密码框，键盘读不到密码");
        none.id = 0u;
        (void)lnv_node_focus(p->ui, none, LNV_FOCUS_PROGRAM);
        s.until_free = true;
        break;
    }
    case 31u:
        expect(covered == 0.0f, "键盘收起来，下面空出来了");
        expect(dt_device_typed(NULL) != LNV_OK, "没有框在打字");
        s.done = true;
        break;
    default: s.done = true; break;
    }
    return s;
}
