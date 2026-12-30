/*
 * The page where things are typed (T7-IOS-01): each field says what to type, and the program looks whether it has come out right. What the
 * user has typed is not written down anywhere, only whether it is right and which character is not.
 * SPDX-License-Identifier: MIT
 */
#include "typing.h"
#include "lunivect/ui_pro.h"

#include <stdio.h>
#include <string.h>

#define FAMILY "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7"      /* three people, one character */
#define FLAG "\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3"
#define THUMB "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"                                              /* with a skin */
#define SMILE "\xF0\x9F\x98\x80"

static const struct {
    const char *node, *path, *what, *want;
} k_field[DT_FIELD_COUNT] = {
    {"type0", "type.r0", "中文", "你好，世界"},
    {"type1", "type.r1", "英文", "Hello there"},
    {"type2", "type.r2", "删表情", "A"},
    {"type3", "type.r3", "邮箱", "a.b@c.cn"},
    {"type4", "type.r4", "数字", "8642"},
    {"type5", "type.r5", "密码", "abc123"},
    {"type6", "type.r6", "多行", "第一行\n第二行"},
};

/* What is left after each press of Backspace; nothing in between may ever be seen. */
static const char *const k_left[] = {("A" SMILE THUMB FAMILY FLAG), ("A" SMILE THUMB FAMILY), ("A" SMILE THUMB), ("A" SMILE), "A"};

const char *dt_typing_left(uint32_t presses) { return k_left[presses]; }

const char *dt_typing_text(const DtPages *p, uint32_t i, char *buf, size_t cap)
{
    if (i == DT_FIELD_LINES) {
        size_t n = 0u;
        if (lnv_text_area_get_text(p->ui, p->field[i], 0u, buf, cap - 1u, &n) != LNV_OK) n = 0u;
        buf[n] = '\0';
        return buf;
    } else {
        const char *s = lnv_node_get_string(p->ui, p->field[i], LNV_PROP_TEXT, NULL);
        return s != NULL ? s : "";
    }
}

/* The first character that is not the wanted one, from 1; 0: they are the same. */
static uint32_t dt_differs(const char *is, const char *want)
{
    uint32_t n = 1u;
    size_t i = 0u;
    while (is[i] != '\0' && is[i] == want[i]) {
        ++i;
        if (((unsigned char)want[i] & 0xC0u) != 0x80u) ++n;
    }
    return is[i] == '\0' && want[i] == '\0' ? 0u : n;
}

static void dt_judge(DtPages *p, uint32_t i, bool left)
{
    char buf[256], says[96];
    const char *is = dt_typing_text(p, i, buf, sizeof(buf));
    const uint32_t wrong = dt_differs(is, k_field[i].want);
    const bool right = wrong == 0u;
    if (is[0] == '\0') (void)snprintf(says, sizeof(says), " ");
    else if (right) (void)snprintf(says, sizeof(says), "✓ 对");
    else if (strncmp(is, k_field[i].want, strlen(is)) == 0) (void)snprintf(says, sizeof(says), "还没打完");
    else if (i == DT_FIELD_EMOJI) (void)snprintf(says, sizeof(says), "继续按删除键");
    else (void)snprintf(says, sizeof(says), "第 %u 个字不一样", wrong);
    dt_pages_say(p, k_field[i].path, says);
    if (i == DT_FIELD_EMOJI && !right) {
        uint32_t k;
        bool whole = false;
        for (k = 0u; k < LNV_ARRAY_COUNT(k_left); ++k) whole = whole || strcmp(is, k_left[k]) == 0;
        if (!whole && !p->broken_emoji) {
            p->broken_emoji = true;
            dt_report_line(p->report, "打字：删表情删出了半个");
        }
    }
    if (right && !p->typed[i]) {
        p->typed[i] = true;
        dt_report_line(p->report, "打字：%s：对", k_field[i].what);
    } else if (left && !right && is[0] != '\0' && !p->probed) {
        dt_report_line(p->report, "打字：%s：第 %u 个字不对", k_field[i].what, wrong);
    }
}

static uint32_t dt_which(const DtPages *p, LnvNode node)
{
    uint32_t i;
    for (i = 0u; i < DT_FIELD_COUNT; ++i) {
        if (p->field[i].id == node.id) return i;
    }
    return DT_FIELD_COUNT;
}

static void on_change(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const uint32_t i = dt_which(p, e->current);
    LNV_UNUSED(ui);
    if (i < DT_FIELD_COUNT) dt_judge(p, i, false);
}

static void on_left(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    const uint32_t i = dt_which(p, e->current);
    LNV_UNUSED(ui);
    if (i < DT_FIELD_COUNT) dt_judge(p, i, true);
}

static void on_again(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    uint32_t i;
    LNV_UNUSED(e);
    for (i = 0u; i < DT_FIELD_COUNT; ++i) {
        const char *text = i == DT_FIELD_EMOJI ? k_left[0] : "";
        (void)lnv_node_set_string(ui, p->field[i], LNV_PROP_TEXT, text);
        p->typed[i] = false;
        dt_pages_say(p, k_field[i].path, " ");
    }
    p->broken_emoji = false;
}

LnvResult dt_typing_register(DtPages *p) { return lnv_ui_register_handler(p->ui, "onTypeAgain", on_again, p); }

LnvResult dt_typing_create(DtPages *p)
{
    uint32_t i;
    LnvResult r = LNV_OK;
    for (i = 0u; i < DT_FIELD_COUNT && r == LNV_OK; ++i) {
        p->field[i] = lnv_ui_find(p->ui, lnv_ui_root(p->ui), k_field[i].node);
        dt_pages_say(p, k_field[i].path, " ");
        r = lnv_node_on(p->ui, p->field[i], LNV_UI_EVENT_CHANGE, 0u, on_change, p, NULL);
        if (r == LNV_OK) r = lnv_node_on(p->ui, p->field[i], LNV_UI_EVENT_FOCUS_LOST, 0u, on_left, p, NULL);
    }
    if (r == LNV_OK) r = lnv_node_set_string(p->ui, p->field[DT_FIELD_EMOJI], LNV_PROP_TEXT, k_left[0]);
    return r;
}
