/*
 * The page for a computer: see desk.h.
 * SPDX-License-Identifier: MIT
 */
#include "desk.h"

#include "lunivect/core/files.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
    const char *title, *first, *second;        /* the halves, for the report; NULL: there is none */
    bool seen;                                 /* somebody has to look */
} k_do[DT_DESK_COUNT] = {
    {"屏幕最上面的菜单", "用鼠标点了", "用键盘按了", true},
    {"把文件拖进来", "收到文件", NULL, false},
    {"把文件拖出去", "别的程序收下了", NULL, true},
    {"拖标签，变成窗口再放回来", "拖出去了", "拖回来了", true},
    {"复制粘贴", "别的程序贴了", "贴回来了", true},
    {"打字", "照着打对了三行", NULL, true},
    {"三种窗口背景", "三个窗口都开了", NULL, true},
    {"改大小", NULL, NULL, true},
    {"全屏", "第一次答了", "第二次答了", false},
    {"锁屏再回来", "锁了又回来，画出来了", NULL, true},
    {"播放键", "停了又放", NULL, false},
    {"旁白", "五件事都做到了", NULL, false},
};

static uint32_t dt_desk_all(uint32_t what)
{
    return (k_do[what].first != NULL ? DT_DESK_FIRST : 0u) | (k_do[what].second != NULL ? DT_DESK_SECOND : 0u) | (k_do[what].seen ? DT_DESK_SEEN : 0u);
}

static void dt_desk_tell(DtPages *p, uint32_t what)
{
    const DtDesk *d = &p->desk;
    const uint32_t all = dt_desk_all(what), got = d->got[what];
    char path[16], text[192], missing[64] = "";
    (void)snprintf(path, sizeof(path), "desk.t%u", (unsigned)what);
    if (!d->bad[what] && got != 0u && got != all) {
        const char *next = (all & ~got & DT_DESK_FIRST) != 0u ? k_do[what].first : (all & ~got & DT_DESK_SECOND) != 0u ? k_do[what].second : "按“对”或者“不对”";
        (void)snprintf(missing, sizeof(missing), "（还差：%s）", next);
    }
    (void)snprintf(text, sizeof(text), "%s  %u. %s%s", d->bad[what] ? "✗" : got == all ? "✓" : "○", (unsigned)what + 1u, k_do[what].title, missing);
    dt_pages_say(p, path, text);
}

void dt_desk_done(DtPages *p, uint32_t what, uint32_t half)
{
    DtDesk *d = &p->desk;
    if (what >= DT_DESK_COUNT || (half & dt_desk_all(what)) == 0u || (d->got[what] & half) == half) return;
    d->got[what] |= half;
    dt_report_line(p->report, "桌面：%s：%s", k_do[what].title,
                   half == DT_DESK_FIRST ? k_do[what].first : half == DT_DESK_SECOND ? k_do[what].second : "看起来对");
    dt_desk_tell(p, what);
}

void dt_desk_forget(DtPages *p, uint32_t what)
{
    if (what >= DT_DESK_COUNT) return;
    p->desk.got[what] = 0u;
    p->desk.bad[what] = false;
    dt_desk_tell(p, what);
}

void dt_desk_say(DtPages *p, uint32_t what, const char *format, ...)
{
    char path[16], text[320];
    va_list args;
    va_start(args, format);
    if (vsnprintf(text, sizeof(text), format, args) < 0) text[0] = '\0';
    va_end(args);
    if (what >= DT_DESK_COUNT) return;
    (void)snprintf(path, sizeof(path), "desk.n%u", (unsigned)what);
    dt_pages_say(p, path, text);
    if (text[0] != '\0') dt_report_line(p->report, "桌面：%s：%s", k_do[what].title, text);
}

void dt_desk_resize_tell(DtPages *p, const DtDeskResize *r)
{
    const double rate = r != NULL && r->avg_gap_ms > 0.0 ? 1000.0 / r->avg_gap_ms : 0.0;
    if (p == NULL || r == NULL || r->steps == 0u) return;
    dt_desk_say(p, DT_DESK_SIZE,
                "共 %u 步（%.1f 步/秒），间隔平均 %.1f、最长 %.1f 毫秒；%u 帧每帧：等显示 %.2f、布局 %.2f、拿画布 %.2f、画 %.2f、等调度 %.2f、呈交 %.2f 毫秒",
                r->steps, rate, r->avg_gap_ms, r->max_gap_ms, r->frames, r->wait_ms, r->layout_ms, r->next_ms, r->draw_ms, r->sched_ms, r->present_ms);
}

void dt_desk_head(DtPages *p, const char *text) { dt_pages_say(p, "desk.head", text); }

void dt_desk_look(DtPages *p)
{
    uint32_t i, heard = 0u;
    if (!p->computer) return;
    if (p->typed[DT_FIELD_CHINESE] && p->typed[DT_FIELD_ENGLISH] && p->typed[DT_FIELD_EMOJI]) dt_desk_done(p, DT_DESK_TYPE, DT_DESK_FIRST);
    if (p->sound.done[DT_SOUND_BUTTONS]) dt_desk_done(p, DT_DESK_PLAY, DT_DESK_FIRST);
    for (i = 0u; i < DT_VOICE_COUNT; ++i) heard += p->voice.done[i] ? 1u : 0u;
    if (heard == DT_VOICE_COUNT) dt_desk_done(p, DT_DESK_HEAR, DT_DESK_FIRST);
}

/* ==== The buttons ============================================================================= */

/* The number behind the name of a button: "act3". */
static uint32_t dt_desk_number(const LnvUi *ui, LnvNode node)
{
    const char *name = lnv_node_name(ui, node);
    while (name != NULL && *name != '\0' && (*name < '0' || *name > '9')) name++;
    return name != NULL && *name != '\0' ? (uint32_t)strtoul(name, NULL, 10) : UINT32_MAX;
}

static void on_act(LnvUi *ui, LnvUiEvent *e, void *user)
{
    static const uint32_t of[DT_DESK_ACT_COUNT] = {DT_DESK_CLIP, DT_DESK_CLIP, DT_DESK_GLASS, DT_DESK_FULL};
    DtPages *p = (DtPages *)user;
    const uint32_t act = dt_desk_number(ui, e->current);
    LnvResult r;
    if (act >= DT_DESK_ACT_COUNT) return;
    r = p->desk.host != NULL ? p->desk.host->act(p->desk.host->user, act) : LNV_ERR_UNSUPPORTED;
    if (r != LNV_OK) dt_desk_say(p, of[act], "做不了：%s", lnv_result_name(r));
}

static void on_go(LnvUi *ui, LnvUiEvent *e, void *user) { dt_pages_open((DtPages *)user, dt_desk_number(ui, e->current)); }

static void on_good(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const uint32_t what = dt_desk_number(ui, e->current);
    if (what >= DT_DESK_COUNT) return;
    if (p->desk.bad[what]) {
        p->desk.bad[what] = false;
        dt_report_line(p->report, "桌面：%s：不是不对", k_do[what].title);
    }
    dt_desk_done(p, what, DT_DESK_SEEN);
    dt_desk_tell(p, what);
}

static void on_bad(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const uint32_t what = dt_desk_number(ui, e->current);
    if (what >= DT_DESK_COUNT || p->desk.bad[what]) return;
    p->desk.bad[what] = true;
    p->desk.got[what] &= ~DT_DESK_SEEN;
    dt_desk_tell(p, what);
    dt_desk_say(p, what, "记下了：不对。发结果的时候，写一句哪里不对。");
}

/* ==== A question in full screen =============================================================== */

/* What the small window of Metal's says about our picture. */
static const char *const k_answer[3] = {"Direct", "Composited", "没有找到这两个词"};

static void on_full(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const uint32_t i = dt_desk_number(ui, e->current);
    if (i >= LNV_ARRAY_COUNT(k_answer) || p->desk.answers >= 2u) return;
    p->desk.answer[p->desk.answers] = i;
    p->desk.answers += 1u;
    dt_desk_done(p, DT_DESK_FULL, p->desk.answers == 1u ? DT_DESK_FIRST : DT_DESK_SECOND);
    if (p->desk.answers == 2u) {
        dt_desk_say(p, DT_DESK_FULL, "能拖文件进来时：%s；关掉以后：%s", k_answer[p->desk.answer[0]], k_answer[p->desk.answer[1]]);
    }
    if (p->desk.host != NULL) p->desk.host->answer(p->desk.host->user);
}

/* ==== Dragging ================================================================================ */

static void on_drop(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)e->args;
    uint32_t i, folders = 0u, gone = 0u;
    LNV_UNUSED(ui);
    if (a == NULL) return;
    if (a->result != LNV_OK) {
        dt_desk_say(p, DT_DESK_DROP, "拿不到内容：%s", lnv_result_name(a->result));
        return;
    }
    for (i = 0u; i < a->file_count; ++i) {     /* never what they are called */
        LnvFileInfo info = lnv_file_info_default();
        if (lnv_fs_stat(a->files[i], 0u, &info) != LNV_OK) gone += 1u;
        else if (info.type == LNV_FILE_TYPE_FOLDER) folders += 1u;
    }
    dt_desk_say(p, DT_DESK_DROP, "收到 %u 个，其中文件夹 %u 个，打不开的 %u 个%s", a->file_count, folders, gone, a->external ? "" : "（是这个程序自己的）");
    if (a->external && a->file_count > 0u && gone == 0u) dt_desk_done(p, DT_DESK_DROP, DT_DESK_FIRST);
}

/* "file://" and the path, as RFC 3986 wants it. */
static LnvResult dt_desk_address(const char *path, LnvStrBuf *out)
{
    LnvResult r = lnv_strbuf_append_cstr(out, path[0] == '/' ? "file://" : "file:///");
    for (; *path != '\0' && r == LNV_OK; ++path) {
        const unsigned char c = (unsigned char)*path;
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~/:", (int)c) != NULL;
        r = plain ? lnv_strbuf_appendf(out, "%c", (int)c) : lnv_strbuf_appendf(out, "%%%02X", (unsigned)c);
    }
    return r;
}

static LnvResult dt_desk_provide(void *user, const char *type, LnvStrBuf *out)
{
    const DtPages *p = (const DtPages *)user;
    return strcmp(type, "text/uri-list") == 0 && p->desk.host != NULL ? dt_desk_address(p->desk.host->file, out) : LNV_ERR_NOT_FOUND;
}

/* Only now somebody wants it. */
static LnvResult dt_desk_make(void *user)
{
    static const char text[] = "这是从 Lunivect 检查程序里拖出来的，松开鼠标的时候才写好。看得见这行字就对了，可以删掉。\n";
    DtPages *p = (DtPages *)user;
    p->desk.made += 1u;
    return lnv_fs_write_all(p->desk.host->file, text, sizeof(text) - 1u, 0u);
}

static void on_lift(LnvUi *ui, LnvUiEvent *e, void *user)
{
    static const char *const types[] = {"text/uri-list"};
    DtPages *p = (DtPages *)user;
    LnvDataOffer offer = lnv_data_offer_default();
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LnvResult r;
    if (p->desk.host == NULL || p->desk.host->file == NULL) return;
    offer.types = types;
    offer.type_count = 1u;
    offer.provide = dt_desk_provide;
    offer.make_files = dt_desk_make;
    offer.user = p;
    d.offer = &offer;
    d.allowed = LNV_DRAG_ACTION_COPY;
    p->desk.made = 0u;
    r = lnv_ui_start_drag(ui, e->current, &d);
    if (r != LNV_OK) dt_desk_say(p, DT_DESK_DRAG, "拖不起来：%s", lnv_result_name(r));
}

static void on_let_go(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)e->args;
    LNV_UNUSED(ui);
    if (a == NULL) return;
    if (a->external && a->action != LNV_DRAG_ACTION_NONE) {
        dt_desk_say(p, DT_DESK_DRAG, "收下了，文件写了 %u 次", p->desk.made);
        dt_desk_done(p, DT_DESK_DRAG, DT_DESK_FIRST);
    } else {
        dt_desk_say(p, DT_DESK_DRAG, "没有人收下%s%s", a->result != LNV_OK ? "：" : "", a->result != LNV_OK ? lnv_result_name(a->result) : "");
    }
}

/* ==== The tabs ================================================================================ */

static const char *const k_tab[3] = {"甲", "乙", "丙"};

static void on_layout(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    uint32_t i, out = 0u;
    LNV_UNUSED(e);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_tab); ++i) {
        bool floats = false;
        if (lnv_dock_space_is_floating(ui, p->desk.dock, k_tab[i], &floats) == LNV_OK && floats) out += 1u;
    }
    if (out > p->desk.out) dt_desk_done(p, DT_DESK_DOCK, DT_DESK_FIRST);
    if (out < p->desk.out) dt_desk_done(p, DT_DESK_DOCK, DT_DESK_SECOND);
    if (out != p->desk.out) dt_desk_say(p, DT_DESK_DOCK, "现在有 %u 个在自己的窗口里", out);
    p->desk.out = out;
}

static LnvResult dt_desk_tabs(DtPages *p)
{
    LnvUi *ui = p->ui;
    uint32_t i;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &p->desk.dock);
    if (r == LNV_OK) r = lnv_node_set_length(ui, p->desk.dock, LNV_PROP_HEIGHT, lnv_length_dp(220.0f));
    if (r == LNV_OK) r = lnv_node_set_bool(ui, p->desk.dock, LNV_PROP_ALLOW_CLOSE, false);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_find(ui, lnv_ui_root(ui), "deskDock"), p->desk.dock);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_tab) && r == LNV_OK; ++i) {
        LnvDockPanelDesc desc = lnv_dock_panel_desc_default();
        char text[64];
        desc.panel_id = desc.title_utf8 = k_tab[i];
        (void)snprintf(text, sizeof(text), "这里是“%s”", k_tab[i]);
        r = lnv_node_create(ui, LNV_WIDGET_TEXT, &desc.content);
        if (r == LNV_OK) r = lnv_node_set_string(ui, desc.content, LNV_PROP_TEXT, text);
        if (r == LNV_OK) r = lnv_dock_space_add_panel(ui, p->desk.dock, &desc, i == 2u ? k_tab[0] : NULL, i == 2u ? LNV_DOCK_DROP_RIGHT : LNV_DOCK_DROP_CENTER, 0.5f);
    }
    if (r == LNV_OK) r = lnv_dock_space_activate_panel(ui, p->desk.dock, k_tab[0]);
    if (r == LNV_OK) r = lnv_node_on(ui, p->desk.dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, on_layout, p, NULL);
    return r;
}

/* ==== Making it =============================================================================== */

LnvResult dt_desk_register(DtPages *p)
{
    static const struct {
        const char *name;
        LnvUiHandlerFn fn;
    } handlers[] = {{"onDesk", on_act}, {"onDeskGo", on_go}, {"onDeskGood", on_good}, {"onDeskBad", on_bad}, {"onDeskFull", on_full}};
    LnvResult r = LNV_OK;
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(handlers) && r == LNV_OK; ++i) r = lnv_ui_register_handler(p->ui, handlers[i].name, handlers[i].fn, p);
    return r;
}

void dt_desk_begin(DtPages *p)
{
    uint32_t i;
    for (i = 0u; i < DT_DESK_COUNT; ++i) {
        char path[16];
        (void)snprintf(path, sizeof(path), "desk.n%u", (unsigned)i);
        dt_pages_say(p, path, "");
        dt_desk_tell(p, i);
    }
    dt_desk_head(p, "");
    dt_pages_say(p, "desk.ask", "");
}

LnvResult dt_desk_create(DtPages *p)
{
    LnvUi *ui = p->ui;
    const LnvNode root = lnv_ui_root(ui), in = lnv_ui_find(ui, root, "deskDrop"), out = lnv_ui_find(ui, root, "deskDrag");
    LnvResult r = lnv_node_set_string(ui, in, LNV_PROP_DROP_TYPES, "text/uri-list");
    if (r == LNV_OK) r = lnv_node_on(ui, in, LNV_UI_EVENT_DROP, 0u, on_drop, p, NULL);
    if (r == LNV_OK) r = lnv_node_on(ui, out, LNV_UI_EVENT_DRAG_PREPARE, 0u, on_lift, p, NULL);
    if (r == LNV_OK) r = lnv_node_on(ui, out, LNV_UI_EVENT_DRAG_FINISH, 0u, on_let_go, p, NULL);
    return r;
}

void dt_desk_set(DtPages *p, const DtDeskHost *host)
{
    LnvResult r = LNV_OK;
    p->desk.host = host;
    if (!p->computer) r = dt_desk_tabs(p);
    if (r != LNV_OK) dt_desk_say(p, DT_DESK_DOCK, "做不出来：%s", lnv_result_name(r));
    dt_pages_computer(p);
}
