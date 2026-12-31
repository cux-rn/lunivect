/*
 * --self-test: what the system's text input can do to a text, in every order (T7-IOS-01). The calls of a step come one after the other, as
 * from a real keyboard; then the control and the keyboard have to agree. ImeProbe.java does the same on Android.
 * SPDX-License-Identifier: MIT
 */
#include "typing.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>
#include <string.h>

#define PROBE_LONG_MS 4000               /* to agree in, */
#define PROBE_LOOKS 60u                  /* and that often at least: a machine that others use too stands still for many seconds now and then */
#define PROBE_ROUNDS 40u
#define PROBE_RANDOM 1500u
#define PROBE_BATCH 100u

typedef struct Probe {
    uint32_t phase, step;
    uint32_t field;
    uint32_t calm;                       /* frames in which they agreed */
    uint32_t looks;                      /* frames altogether */
    int64_t since_ns, rest_until_ns;
    bool waiting;                        /* for them to agree */
    bool mirror;                         /* false: the keyboard has something else on purpose */
    bool any;                            /* whatever it is, but both the same */
    uint32_t bad;                        /* of a phase with many rounds */
    uint64_t dice;
    char name[96];
    LnvStrBuf want;
    const char *marked;                  /* what is being composed: "" nothing, NULL not known; a constant */
} Probe;

static Probe g_probe;

static void kb(DtTypeWhat what, const char *text) { (void)dt_device_type(what, text, lnv_vec2(0.0f, 0.0f)); }
static void ins(const char *text) { kb(DT_TYPE_INSERT, text); g_probe.marked = ""; }
static void mark(const char *text) { kb(DT_TYPE_MARK, text); g_probe.marked = text; }
static void done(void) { kb(DT_TYPE_UNMARK, ""); g_probe.marked = ""; }
/* No keyboard does these in the middle of a composition, and what is left of it then is not said anywhere. */
static void unsure(void) { if (g_probe.marked != NULL && g_probe.marked[0] != '\0') g_probe.marked = NULL; }
static void del(void) { kb(DT_TYPE_DELETE, ""); unsure(); }
static void sel(uint32_t from, uint32_t to) { (void)dt_device_type(DT_TYPE_SELECT, "", lnv_vec2((float)from, (float)to)); unsure(); }
static void swap(uint32_t from, uint32_t to, const char *text)
{
    (void)dt_device_type(DT_TYPE_REPLACE, text, lnv_vec2((float)from, (float)to));
    unsure();
}

static uint32_t dice(uint32_t sides)
{
    g_probe.dice = g_probe.dice * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(g_probe.dice >> 33u) % sides;
}

static void set_text(DtPages *p, uint32_t field, const char *text)
{
    g_probe.marked = "";
    if (field == DT_FIELD_LINES) (void)lnv_text_area_set_text(p->ui, p->field[field], text, strlen(text));
    else (void)lnv_node_set_string(p->ui, p->field[field], LNV_PROP_TEXT, text);
}

/* What the keyboard takes for the composition is what was composed. */
static bool marked_agrees(LnvStr text)
{
    const char *want = g_probe.marked;
    uint32_t from = 0u, to = 0u;
    const LnvResult r = dt_device_typed_marked(&from, &to);
    if (want == NULL) return r == LNV_OK || r == LNV_ERR_NOT_FOUND;
    if (want[0] == '\0') return r == LNV_ERR_NOT_FOUND;
    return r == LNV_OK && from <= to && to <= text.len && lnv_str_eq(lnv_str_make(text.ptr + from, to - from), lnv_str_make(want, strlen(want)));
}

/* The control's text and selection. */
static bool get_text(DtPages *p, uint32_t field, LnvStrBuf *out, LnvTextRange *at)
{
    memset(at, 0, sizeof(*at));
    if (field == DT_FIELD_LINES) {
        size_t n = 0u, got = 0u;
        if (lnv_text_area_byte_length(p->ui, p->field[field], &n) != LNV_OK || lnv_strbuf_reserve(out, n + 1u) != LNV_OK ||
            lnv_text_area_get_text(p->ui, p->field[field], 0u, out->data, n + 1u, &got) != LNV_OK) {
            return false;
        }
        out->len = got;
        return lnv_text_area_get_selection(p->ui, p->field[field], at) == LNV_OK;
    }
    {
        size_t n = 0u;
        const char *s = lnv_node_get_string(p->ui, p->field[field], LNV_PROP_TEXT, &n);
        const LnvStr all = {s, n};
        if (s != NULL && n != 0u && lnv_strbuf_append(out, all) != LNV_OK) return false;
        return lnv_text_field_get_selection(p->ui, p->field[field], at) == LNV_OK;
    }
}

static void rest(uint32_t ms) { g_probe.rest_until_ns = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS; }

/* Into the field, with this text and the caret behind it. On Android the keyboard of the device then ends what it was composing, through
 * the same connection that this types through, and it takes its time for that: nobody types on both at once. */
static void begin(DtPages *p, uint32_t field, const char *text)
{
    LnvTextRange end;
    end.start_byte = end.end_byte = (uint32_t)strlen(text);
    g_probe.field = field;
    (void)lnv_node_focus(p->ui, p->field[field], LNV_FOCUS_POINTER);
    set_text(p, field, text);
    if (field == DT_FIELD_LINES) (void)lnv_text_area_set_selection(p->ui, p->field[field], end);
    else (void)lnv_text_field_set_selection(p->ui, p->field[field], end);
    if (dt_device_keeps_typed()) rest(400u);
}

static void check(const char *name, const char *want, bool mirror)
{
    lnv_strbuf_clear(&g_probe.want);
    g_probe.any = want == NULL || lnv_strbuf_append_cstr(&g_probe.want, want) != LNV_OK;
    g_probe.mirror = mirror;
    g_probe.waiting = true;
    g_probe.calm = g_probe.looks = 0u;
    g_probe.since_ns = lnv_time_now_ns();
    (void)snprintf(g_probe.name, sizeof(g_probe.name), "%s", name);
}

static bool agree(DtPages *p)
{
    LnvStrBuf control, keyboard;
    LnvTextRange at;
    uint32_t from = 0u, to = 0u;
    bool same;
    lnv_strbuf_init(&control, lnv_context_allocator(p->ctx));
    lnv_strbuf_init(&keyboard, lnv_context_allocator(p->ctx));
    same = get_text(p, g_probe.field, &control, &at) && (g_probe.any || lnv_str_eq(lnv_strbuf_view(&control), lnv_strbuf_view(&g_probe.want)));
    if (same && g_probe.mirror) {
        same = dt_device_typed(&keyboard) == LNV_OK && lnv_str_eq(lnv_strbuf_view(&control), lnv_strbuf_view(&keyboard)) &&
               dt_device_typed_selection(&from, &to) == LNV_OK && from == at.start_byte && to == at.end_byte &&
               marked_agrees(lnv_strbuf_view(&keyboard));
    }
    lnv_strbuf_destroy(&keyboard);
    lnv_strbuf_destroy(&control);
    return same;
}

/* For who looks for the reason: how long both are and where their selections are. Nothing of the text. */
static void differs(DtPages *p)
{
    LnvStrBuf control, keyboard;
    LnvTextRange at;
    uint32_t from = 0u, to = 0u, mark_from = 0u, mark_to = 0u, same = 0u;
    bool marked;
    lnv_strbuf_init(&control, lnv_context_allocator(p->ctx));
    lnv_strbuf_init(&keyboard, lnv_context_allocator(p->ctx));
    (void)get_text(p, g_probe.field, &control, &at);
    (void)dt_device_typed(&keyboard);
    (void)dt_device_typed_selection(&from, &to);
    marked = dt_device_typed_marked(&mark_from, &mark_to) == LNV_OK;
    while (same < control.len && same < keyboard.len && control.data[same] == keyboard.data[same]) same += 1u;
    dt_report_line(p->report, "    应当 %u 字节；框 %u 字节、选中 %u–%u；键盘 %u 字节、选中 %u–%u，组合%s %u–%u，应当有 %d 字节；前 %u 字节一样", (unsigned)g_probe.want.len, (unsigned)control.len,
                   (unsigned)at.start_byte, (unsigned)at.end_byte, (unsigned)keyboard.len, (unsigned)from, (unsigned)to, marked ? "" : "没有",
                   (unsigned)mark_from, (unsigned)mark_to, g_probe.marked != NULL ? (int)strlen(g_probe.marked) : -1, (unsigned)same);
    lnv_strbuf_destroy(&keyboard);
    lnv_strbuf_destroy(&control);
}

/* ---- The phases: each does one step and says what comes of it; false: it has none left ---------- */

static bool words(DtPages *p, uint32_t field, uint32_t step)
{
    static const char *const k_pinyin[] = {"n", "ni", "ni h", "ni ha", "ni hao"};
    uint32_t i;
    switch (step) {
    case 0u: begin(p, field, ""); check("打字：空的", "", true); break;
    case 1u:
        for (i = 1u; i <= 5u; ++i) {
            char part[6];
            (void)snprintf(part, sizeof(part), "%.*s", (int)i, "hello");
            mark(part);
        }
        ins("hello ");
        check("打字：英文", "hello ", true);
        break;
    case 2u:
        for (i = 0u; i < LNV_ARRAY_COUNT(k_pinyin); ++i) mark(k_pinyin[i]);
        check("打字：拼音还没上屏", "hello ni hao", true);
        break;
    case 3u: ins("你好"); check("打字：拼音", "hello 你好", true); break;
    case 4u:                             /* Korean on iOS takes back what it has and types it again with one part more */
        ins("ㅎ"); del(); ins("하"); del(); ins("한"); ins("ㄱ"); del(); ins("그"); del(); ins("글");
        check("打字：韩文", "hello 你好한글", true);
        break;
    case 5u:
        mark("か"); mark("かん"); mark("かんじ"); mark("漢字"); done();
        check("打字：日文", "hello 你好한글漢字", true);
        break;
    case 6u: swap(0u, 5u, "Hallo"); check("打字：更正一个词", "Hallo 你好한글漢字", true); break;
    case 7u: mark("quick"); mark(""); done(); check("打字：打一半不要了", NULL, true); break;
    case 8u:
        swap(0u, 0u, "Hallo 你好한글漢字");
        sel(5u, 5u); ins("!"); sel(7u, 9u); ins("您");
        check("打字：在中间改", "Hallo! 您한글漢字", true);
        break;
    case 9u: sel(8u, 9u); del(); check("打字：删选中的", "Hallo! 您글漢字", true); break;
    case 10u:
        begin(p, field, "x");
        check("打字：换一段字", "x", true);
        break;
    case 11u:
        ins("👍🏽"); ins("🇨🇳"); ins("👨‍👩‍👧"); ins("é");
        check("打字：表情", "x👍🏽🇨🇳👨‍👩‍👧é", true);
        break;
    case 12u: del(); del(); check("打字：表情一次删一个", "x👍🏽🇨🇳", true); break;
    case 13u: del(); del(); check("打字：表情删完", "x", true); break;
    default: return false;
    }
    return true;
}

static bool fast(DtPages *p, uint32_t field, uint32_t step)
{
    LnvStrBuf all;
    uint32_t w;
    if (step == 0u) {
        begin(p, field, "");
        check("连打：空的", "", true);
        return true;
    }
    if (step > 1u) return false;
    lnv_strbuf_init(&all, lnv_context_allocator(p->ctx));
    for (w = 0u; w < 120u; ++w) {
        static const char *const k_first[] = {"好", "word", "é"};
        char word[24];
        size_t n;
        (void)snprintf(word, sizeof(word), "%s%u", k_first[w % 3u], (unsigned)w);
        for (n = 1u; n <= strlen(word); ++n) {
            char part[24];
            if (((unsigned char)word[n] & 0xC0u) == 0x80u) continue;         /* inside of a character */
            (void)snprintf(part, sizeof(part), "%.*s", (int)n, word);
            mark(part);
        }
        (void)lnv_strbuf_append_cstr(&all, word);
        (void)lnv_strbuf_append_char(&all, ' ');
        (void)snprintf(word + strlen(word), sizeof(word) - strlen(word), " ");
        ins(word);
    }
    check("连打 120 个词", lnv_strbuf_cstr(&all), true);
    lnv_strbuf_destroy(&all);
    return true;
}

static bool password(DtPages *p, uint32_t step)
{
    switch (step) {
    case 0u: begin(p, DT_FIELD_PASSWORD, ""); check("密码：空的", "", true); break;
    case 1u: ins("a"); ins("b"); ins("c"); ins("d"); check("密码", "abcd", false); break;
    case 2u: sel(2u, 2u); ins("é"); ins("X"); check("密码：中间插字", "abéXcd", false); break;
    case 3u: ins("你"); ins("Y"); ins("😀"); ins("Z"); check("密码：再插几个", "abéX你Y😀Zcd", false); break;
    case 4u: del(); ins("1"); check("密码：删一个", "abéX你Y😀1cd", false); break;
    case 5u: mark("k"); mark("ké"); mark("kéy"); done(); check("密码：组合", "abéX你Y😀1kéycd", false); break;
    default: return false;
    }
    return true;
}

static bool application(DtPages *p, uint32_t step)
{
    uint32_t i;
    switch (step) {
    case 0u:
        (void)lnv_node_set_int(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_MAX_LENGTH, 10);
        begin(p, DT_FIELD_ENGLISH, "");
        check("十个字：空的", "", true);
        break;
    case 1u:
        for (i = 0u; i < 20u; ++i) {
            const char digit[2] = {(char)('0' + (char)(i % 10u)), '\0'};
            ins(digit);
        }
        check("十个字：多的不要", "0123456789", true);
        break;
    case 2u: begin(p, DT_FIELD_ENGLISH, ""); check("十个字：清空", "", true); break;
    case 3u: mark("abcdefgh"); mark("abcdefghijklm"); ins("abcdefghijklmnop"); check("十个字：组合着超过", NULL, true); break;
    case 4u:
        (void)lnv_node_clear(p->ui, p->field[DT_FIELD_ENGLISH], LNV_PROP_MAX_LENGTH);
        begin(p, DT_FIELD_ENGLISH, "one");
        check("程序改写：先有几个字", "one", true);
        break;
    case 5u: mark("two"); check("程序改写：正在组合", "onetwo", true); break;
    case 6u: set_text(p, DT_FIELD_ENGLISH, "the application"); check("程序改写：组合到一半", "the application", true); break;
    case 7u: ins("!"); check("程序改写：接着打", NULL, true); break;
    case 8u: begin(p, DT_FIELD_LINES, "short"); check("多行：短的", "short", true); break;
    case 9u: begin(p, DT_FIELD_LINES, "a much longer text than before"); check("多行：换成长的", "a much longer text than before", true); break;
    case 10u: ins(" here"); check("多行：接着打", "a much longer text than before here", true); break;
    case 11u:
        begin(p, DT_FIELD_LINES, "");
        if (dt_device_keeps_typed()) {       /* until it has the new text it types into the old one, and that goes with it (RFC-0025 section 5.2) */
            check("多行：清空", "", true);
            break;
        }
        ins("z");
        check("多行：清空马上打", "z", true);
        break;
    case 12u:
        if (!dt_device_keeps_typed()) return false;
        ins("z");
        check("多行：清空以后打", "z", true);
        break;
    default: return false;
    }
    return true;
}

/* Whatever is not a stop or a comma in the control. */
static bool keeps(DtPages *p, uint32_t field, const char *want)
{
    LnvStrBuf s;
    LnvTextRange at;
    size_t i, k = 0u;
    bool same;
    lnv_strbuf_init(&s, lnv_context_allocator(p->ctx));
    same = get_text(p, field, &s, &at);
    for (i = 0u; same && i < s.len; ++i) {
        if (s.data[i] == '.' || s.data[i] == ',') continue;
        same = s.data[i] == want[k];
        k += 1u;
    }
    lnv_strbuf_destroy(&s);
    return same && want[k] == '\0';
}

/* What the keyboard types for one control does not get into the next. */
static bool changes(DtPages *p, uint32_t step, void (*expect)(bool good, const char *what))
{
    const uint32_t round = step / 3u;
    uint32_t i;
    if (round == PROBE_ROUNDS) {
        expect(g_probe.bad == 0u, "打字时换框 40 轮，字没有跑到别的框");
        return false;
    }
    switch (step % 3u) {
    case 0u:
        set_text(p, DT_FIELD_ENGLISH, "FIELD");
        set_text(p, DT_FIELD_LINES, "the area keeps its own text");
        (void)lnv_node_focus(p->ui, p->field[DT_FIELD_ENGLISH], LNV_FOCUS_POINTER);
        rest(round % 2u * 40u);
        break;
    case 1u:
        for (i = 0u; i < 30u; ++i) ins(".");
        (void)lnv_node_focus(p->ui, p->field[DT_FIELD_LINES], LNV_FOCUS_POINTER);
        for (i = 0u; i < 30u; ++i) ins(",");
        rest(60u);
        break;
    default:
        if (!keeps(p, DT_FIELD_ENGLISH, "FIELD") || !keeps(p, DT_FIELD_LINES, "the area keeps its own text")) g_probe.bad += 1u;
        break;
    }
    return true;
}

static bool long_text(DtPages *p, uint32_t step)
{
    static LnvStrBuf all;
    uint32_t w;
    if (step == 0u) {
        lnv_strbuf_init(&all, lnv_context_allocator(p->ctx));
        while (all.len < 16000u && lnv_strbuf_appendf(&all, "第%u行 line\n", (unsigned)all.len) == LNV_OK) { }
        begin(p, DT_FIELD_LINES, lnv_strbuf_cstr(&all));
        rest(900u);
        return true;
    }
    if (step <= 6u) {
        for (w = 0u; w < 60u; ++w) {
            char word[32];
            (void)snprintf(word, sizeof(word), "长%u-%u ", (unsigned)step, (unsigned)w);
            mark("长");
            mark(word);
            ins(word);
            (void)lnv_strbuf_append_cstr(&all, word);
        }
        rest(step % 2u == 0u ? 50u : 900u);
        return true;
    }
    if (step == 7u) {
        check("一万多字后面接着打 360 个词", lnv_strbuf_cstr(&all), false);
        lnv_strbuf_destroy(&all);
        return true;
    }
    return false;
}

static bool random_edits(DtPages *p, uint32_t field, uint32_t step)
{
    static const char *const k_part[] = {"a", "b ", "é", "你", "好", "😀", "ab你😀", "", "word"};
    char name[96];
    uint32_t i;
    if (step == 0u) {
        begin(p, field, "");
        check("随机编辑：空的", "", true);
        return true;
    }
    if (step > PROBE_RANDOM / PROBE_BATCH) return false;
    for (i = 0u; i < PROBE_BATCH; ++i) {
        const char *s = k_part[dice(LNV_ARRAY_COUNT(k_part))];
        const uint32_t x = dice(40u), y = dice(40u);
        switch (dice(8u)) {
        case 0u: ins(s); break;
        case 1u:
        case 2u: mark(s); break;
        case 3u: done(); break;
        case 4u: del(); break;
        case 5u: sel(x < y ? x : y, x < y ? y : x); break;
        case 6u: swap(x < y ? x : y, x < y ? y : x + 1u, s); break;
        default: ins(s); del(); ins("q"); break;
        }
    }
    (void)snprintf(name, sizeof(name), "随机编辑，第 %u 步", (unsigned)(step * PROBE_BATCH));
    check(name, NULL, true);
    return true;
}

/* A box for a number says nothing of its text to the keyboard, so it gets what is typed and a key for what is deleted (KI-2115). */
static bool number(DtPages *p, uint32_t step, void (*expect)(bool good, const char *what))
{
    static LnvNode box;
    float v;
    switch (step) {
    case 0u:
        box.id = 0u;
        if (lnv_node_create(p->ui, LNV_WIDGET_SPIN_BOX, &box) != LNV_OK ||
            lnv_node_append(p->ui, lnv_node_parent(p->ui, p->field[DT_FIELD_ENGLISH]), box) != LNV_OK) {
            expect(false, "放一个数字框");
            return false;
        }
        (void)lnv_node_set_float(p->ui, box, LNV_PROP_MAX, 99999.0f);
        rest(100u);
        break;
    case 1u: (void)lnv_node_focus(p->ui, box, LNV_FOCUS_POINTER); rest(600u); break;
    case 2u: ins("1"); ins("2"); ins("3"); ins("4"); rest(300u); break;
    case 3u:
        kb(DT_TYPE_DELETE, "");
        if (dt_device_type(DT_TYPE_PRESS_DELETE, "", lnv_vec2(0.0f, 0.0f)) == LNV_ERR_UNSUPPORTED) kb(DT_TYPE_DELETE, "");
        rest(900u);
        break;
    case 4u: ins("5"); ins("\n"); rest(300u); break;
    default:
        v = lnv_node_get_float(p->ui, box, LNV_PROP_VALUE);
        expect(v == 125.0f, "数字框里打四个删两个，再打一个，得 125");
        if (v != 125.0f) dt_report_line(p->report, "    得到 %.0f", (double)v);
        lnv_node_destroy(p->ui, box);
        return false;
    }
    return true;
}

bool dt_probe_frame(DtPages *p, void (*expect)(bool good, const char *what))
{
    Probe *q = &g_probe;
    const int64_t now = lnv_time_now_ns();
    bool more = false;
    if (q->phase == 0u && q->step == 0u && q->want.allocator == NULL) {
        lnv_strbuf_init(&q->want, lnv_context_allocator(p->ctx));
        q->dice = 1u;
        q->marked = "";
    }
    if (now < q->rest_until_ns) return true;
    if (q->waiting) {
        q->calm = agree(p) ? q->calm + 1u : 0u;
        q->looks += 1u;
        if (q->calm < 3u && (q->looks < PROBE_LOOKS || now - q->since_ns < PROBE_LONG_MS * LNV_NS_PER_MS)) return true;
        expect(q->calm >= 3u, q->name);
        if (q->calm < 3u) differs(p);
        q->waiting = false;
    }
    switch (q->phase) {
    case 0u: more = words(p, DT_FIELD_ENGLISH, q->step); break;
    case 1u: more = words(p, DT_FIELD_LINES, q->step); break;
    case 2u: more = fast(p, DT_FIELD_ENGLISH, q->step); break;
    case 3u: more = fast(p, DT_FIELD_LINES, q->step); break;
    case 4u: more = password(p, q->step); break;
    case 5u: more = application(p, q->step); break;
    case 6u: more = changes(p, q->step, expect); break;
    case 7u: more = long_text(p, q->step); break;
    case 8u: more = random_edits(p, DT_FIELD_ENGLISH, q->step); break;
    case 9u: more = random_edits(p, DT_FIELD_LINES, q->step); break;
    case 10u: more = number(p, q->step, expect); break;
    case 11u: {
        LnvNode none;
        uint32_t i;
        none.id = 0u;
        (void)lnv_node_focus(p->ui, none, LNV_FOCUS_PROGRAM);
        for (i = 0u; i < DT_FIELD_COUNT; ++i) set_text(p, i, "");
        lnv_strbuf_destroy(&q->want);
        q->phase += 1u;
        return true;
    }
    default: return false;
    }
    q->step += 1u;
    if (!more) {
        q->phase += 1u;
        q->step = 0u;
    }
    return true;
}
