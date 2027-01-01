/*
 * The page for those who listen (T7-A11Y-01).
 * SPDX-License-Identifier: MIT
 */
#include "voice.h"

#include <stdio.h>
#include <string.h>

#define SONGS 100u

#if defined(__ANDROID__)
#  define HOW "先打开读屏：设置 → 无障碍 → TalkBack。左右划是下一个、上一个，点两下是按，在滑杆上上下划是调大小（旧的 TalkBack 按音量键），两根手指划是滚动。"
#else
#  define HOW "先打开读屏：设置 → 辅助功能 → 旁白。左右划是下一个、上一个，点两下是按，上下划是调大小，三根手指划是翻页。"
#endif

/* Of a Mac. */
#define HOW_COMPUTER "先打开旁白：按 ⌘F5，或者到系统设置 → 辅助功能 → 旁白。⌃⌥ 加左右方向键是上一个、下一个，⌃⌥ 加空格是按；进列表和滑杆是 ⌃⌥⇧ 加向下的方向键，然后用方向键，出来是 ⌃⌥⇧ 加向上。"

#define THEN "打开以后闭上眼睛，照着念的做五件事。哪里没有念、念两遍、念得不对，记下来告诉我们。"

static const struct {
    const char *path, *what;
} k_task[DT_VOICE_COUNT] = {
    {"hear.t0", "把“灯”打开"},
    {"hear.t1", "把“亮度”调到一半"},
    {"hear.t2", "在“歌单”里走到“第 30 首”，点两下"},
    {"hear.t3", "在“名字”里打 hello"},
    {"hear.t4", "打开对话框，再关掉"},
};

void dt_voice_tell(DtPages *p)
{
    DtVoice *v = &p->voice;
    uint32_t i;
    v->told_on = v->listens != NULL && v->listens();
    dt_pages_say(p, "hear.on", v->listens == NULL ? "这里不知道读屏开没开。" : v->told_on ? "读屏开着，可以做了。" : "读屏还没有打开，先打开再做。");
    dt_pages_say(p, "hear.how", p->computer ? HOW_COMPUTER THEN : HOW THEN);
    dt_pages_say(p, "hear.off", v->listens != NULL && !v->told_on ? "1" : "");
    for (i = 0u; i < DT_VOICE_COUNT; ++i) {
        char text[160];
        (void)snprintf(text, sizeof(text), "%u. %s%s", i + 1u, p->computer && i == DT_VOICE_SONG ? "在“歌单”里走到“第 30 首”，选中它" : k_task[i].what, v->done[i] ? "：做到了" : "");
        dt_pages_say(p, k_task[i].path, text);
    }
}

static void dt_voice_done(DtPages *p, uint32_t i)
{
    DtVoice *v = &p->voice;
    const bool deaf = v->listens != NULL && !v->listens();
    if (v->done[i] || (deaf && v->tried[i])) return;
    v->tried[i] = true;
    v->done[i] = !deaf;                                        /* who looks instead of listening has not tried what this is for */
    dt_report_line(p->report, "读屏：%s：%s", k_task[i].what, deaf ? "做了，可是读屏没有开，不算" : v->listens != NULL ? "做到了（读屏开着）" : "做到了（不知道读屏开没开）");
    dt_voice_tell(p);
}

/* ==== The songs =============================================================================== */

static uint32_t song_count(const LnvListModel *m) { LNV_UNUSED(m); return SONGS; }
static uint64_t song_key(const LnvListModel *m, uint32_t i) { LNV_UNUSED(m); return (uint64_t)i + 1u; }
static uint32_t song_index(const LnvListModel *m, uint64_t key) { LNV_UNUSED(m); return key >= 1u && key <= SONGS ? (uint32_t)key - 1u : LNV_LIST_NO_INDEX; }
static LnvResult song_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *token = 1u;                                               /* there are never others */
    return LNV_OK;
}
static void song_unsubscribe(LnvListModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }
static const LnvListModelVtbl k_songs = {sizeof(LnvListModelVtbl), song_count, song_key, NULL, song_index, song_subscribe, song_unsubscribe};

static LnvResult song_create(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    const LnvValue padding = lnv_value_thickness(lnv_thickness(12.0f, 10.0f, 12.0f, 10.0f));
    LnvNode text = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_ROW, out);
    LNV_UNUSED(type);
    LNV_UNUSED(user);
    if (r == LNV_OK) r = lnv_node_set(ui, *out, LNV_PROP_PADDING, &padding);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &text);
    if (r == LNV_OK) r = lnv_node_append(ui, *out, text);
    return r;
}

static void song_bind(LnvUi *ui, LnvNode row, const LnvListModel *m, uint32_t index, void *user)
{
    char text[48];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    (void)snprintf(text, sizeof(text), "第 %u 首", index + 1u);
    (void)lnv_node_set_string(ui, lnv_node_first_child(ui, row), LNV_PROP_TEXT, text);
}

/* ==== What is done ============================================================================ */

static void on_lamp(LnvUi *ui, LnvUiEvent *e, void *user)
{
    if (lnv_node_get_bool(ui, e->current, LNV_PROP_CHECKED)) dt_voice_done((DtPages *)user, DT_VOICE_LAMP);
}

static void on_bright(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const float v = lnv_node_get_float(ui, e->current, LNV_PROP_VALUE);
    if (v >= 45.0f && v <= 55.0f) dt_voice_done((DtPages *)user, DT_VOICE_BRIGHT);
}

static void on_song(LnvUi *ui, LnvUiEvent *e, void *user)
{
    if (lnv_list_view_is_selected(ui, e->current, DT_VOICE_SONG_WANTED - 1u)) dt_voice_done((DtPages *)user, DT_VOICE_SONG);
}

static void on_name(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const char *s = lnv_node_get_string(ui, e->current, LNV_PROP_TEXT, NULL);
    /* The keyboard may have made its first letter a capital one. */
    if (s != NULL && (s[0] == 'h' || s[0] == 'H') && strcmp(s + 1, "ello") == 0) dt_voice_done((DtPages *)user, DT_VOICE_NAME);
}

static void on_open(LnvUi *ui, LnvUiEvent *e, void *user)
{
    (void)lnv_dialog_open(ui, ((DtPages *)user)->voice.dialog, e->current);
}

static void on_close(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(e);
    lnv_dialog_close(ui, ((DtPages *)user)->voice.dialog, 0);
}

static void on_closed(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    dt_voice_done((DtPages *)user, DT_VOICE_DIALOG);
}

LnvResult dt_voice_register(DtPages *p)
{
    LnvResult r = lnv_ui_register_handler(p->ui, "onLamp", on_lamp, p);
    if (r == LNV_OK) r = lnv_ui_register_handler(p->ui, "onBright", on_bright, p);
    if (r == LNV_OK) r = lnv_ui_register_handler(p->ui, "onSong", on_song, p);
    if (r == LNV_OK) r = lnv_ui_register_handler(p->ui, "onName", on_name, p);
    if (r == LNV_OK) r = lnv_ui_register_handler(p->ui, "onDialog", on_open, p);
    return r;
}

void dt_voice_begin(DtPages *p) { dt_voice_tell(p); }

LnvResult dt_voice_create(DtPages *p)
{
    DtVoice *v = &p->voice;
    LnvUi *ui = p->ui;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvNode column = {0u}, text = {0u}, button = {0u};
    LnvResult r;
    v->songs = lnv_ui_find(ui, lnv_ui_root(ui), "songs");
    v->name = lnv_ui_find(ui, lnv_ui_root(ui), "name");
    v->model.vtbl = &k_songs;
    del.create_item = song_create;
    del.bind_item = song_bind;
    r = lnv_list_view_set_delegate(ui, v->songs, &del);
    if (r == LNV_OK) r = lnv_list_view_set_model(ui, v->songs, &v->model);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_DIALOG, &v->dialog);
    if (r == LNV_OK) r = lnv_node_set_string(ui, v->dialog, LNV_PROP_TITLE, "对话框");
    if (r == LNV_OK) r = lnv_node_set_length(ui, v->dialog, LNV_PROP_WIDTH, lnv_length_dp(280.0f));
    if (r == LNV_OK) r = lnv_node_on(ui, v->dialog, LNV_UI_EVENT_CLOSE, 0u, on_closed, p, NULL);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &column);
    if (r == LNV_OK) r = lnv_node_set_float(ui, column, LNV_PROP_GAP, 14.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, v->dialog, column);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &text);
    if (r == LNV_OK) r = lnv_node_set_string(ui, text, LNV_PROP_TEXT, p->computer ? "现在只应该念得到这里面的东西。按“好”，或者按 Esc，回到刚才的按钮。"
                                                                              : "现在只应该念得到这里面的东西。按“好”，或者两根手指画一个 Z，回到刚才的按钮。");
    if (r == LNV_OK) r = lnv_node_set_enum(ui, text, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(ui, column, text);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r == LNV_OK) r = lnv_node_set_string(ui, button, LNV_PROP_TEXT, "好");
    if (r == LNV_OK) r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0u, on_close, p, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, column, button);
    return r;
}

void dt_voice_end(DtPages *p)
{
    if (p->voice.songs.id != 0u) (void)lnv_list_view_set_model(p->ui, p->voice.songs, NULL);
    lnv_node_destroy(p->ui, p->voice.dialog);
}

void dt_voice_look(DtPages *p)
{
    if (p->page == DT_PAGE_VOICE && p->voice.listens != NULL && p->voice.listens() != p->voice.told_on) dt_voice_tell(p);
}

void dt_voice_set(DtPages *p, bool (*listens)(void))
{
    p->voice.listens = listens;
    dt_voice_tell(p);
}
