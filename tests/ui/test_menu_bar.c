/*
 * Lunivect UI MenuBar behaviour tests (RFC-0028 §2, T5-WB-02): the bar driven by real pointer and key events.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "../unit/test_synth_font.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_workbench.h"
#include "ui_internal.h"
#include "ui_menu_model_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB_F10 LNV_KEY_FROM_SCANCODE(67u)
#define MB_MORE_SUB_ID (LNV_MENU_MODEL_MAX_TOP_MENUS + 1u)

typedef struct MbCount_ {
    uint32_t n;
    LnvNode focus;                /* the focus while the command ran */
    void (*then)(void *user);     /* runs once, inside the command */
    void *user;
} MbCount_;

typedef struct MbEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    uint8_t *ttf;
    LnvUi *ui;
    LnvNode col, bar, tf, btn, scope, stf;
    LnvMenuModel *m;
    LnvUiHostServices host;
    char clip[64];
    uint32_t clip_sets;
    MbCount_ save, comment, copy, wrap, go;
    LnvCommand c_save, c_comment, c_copy, c_wrap, c_go;
    int64_t ts;
    float w, h;
} MbEnv_;

/* ==== Environment ============================================================================ */

static LnvResult mb_set_clip_(void *user, const char *s)
{
    MbEnv_ *e = (MbEnv_ *)user;
    (void)snprintf(e->clip, sizeof(e->clip), "%s", s);
    e->clip_sets++;
    return LNV_OK;
}

static LnvResult mb_get_clip_(void *user, LnvStrBuf *out)
{
    MbEnv_ *e = (MbEnv_ *)user;
    return lnv_strbuf_append(out, lnv_str_from_cstr(e->clip));
}

static void mb_run_(LnvUi *ui, LnvCommand cmd, void *user)
{
    MbCount_ *c = (MbCount_ *)user;
    void (*then)(void *) = c->then;
    LNV_UNUSED(cmd);
    c->n++;
    c->focus = lnv_ui_focused(ui);
    c->then = NULL;
    if (then != NULL) then(c->user);
}

static void mb_pump_(MbEnv_ *e)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    e->ts += 16 * LNV_NS_PER_MS;
    fi.time_ns = e->ts;
    fi.width = e->w;
    fi.height = e->h;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(e->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e->ui));
    LNV_CHECK_EQ_U64(e->ui->callback_depth, 0u);
}

static void mb_event_(MbEnv_ *e, LnvEventType type)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = e->ts + 1;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
}

static void mb_push_key_(MbEnv_ *e, LnvEventType type, LnvKey key, LnvKeyMods mods, uint32_t sc, bool repeat)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = e->ts + 1;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    ev.u.key.scancode = sc;
    ev.u.key.repeat = repeat;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
}

static void mb_key_(MbEnv_ *e, LnvKey key, LnvKeyMods mods)
{
    mb_push_key_(e, LNV_EVENT_KEY_DOWN, key, mods, 0u, false);
    mb_push_key_(e, LNV_EVENT_KEY_UP, key, mods, 0u, false);
    mb_pump_(e);
}

static void mb_alt_(MbEnv_ *e, bool down, uint32_t sc)
{
    mb_push_key_(e, down ? LNV_EVENT_KEY_DOWN : LNV_EVENT_KEY_UP, LNV_KEY_FROM_SCANCODE(sc), down ? LNV_MOD_ALT : 0u, sc,
                 false);
    mb_pump_(e);
}

static void mb_alt_letter_(MbEnv_ *e, char c)
{
    mb_alt_(e, true, LNV_SCANCODE_LALT);
    mb_key_(e, (LnvKey)c, LNV_MOD_ALT);
    mb_alt_(e, false, LNV_SCANCODE_LALT);
}

static void mb_ptr_(MbEnv_ *e, LnvEventType type, float x, float y, uint32_t button)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = e->ts + 1;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = button;
    ev.u.pointer.clicks = 1u;
    if (type == LNV_EVENT_POINTER_WHEEL) ev.u.pointer.wheel_y = -1.0f;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    mb_pump_(e);
}

static void mb_move_(MbEnv_ *e, float x, float y)
{
    mb_ptr_(e, LNV_EVENT_POINTER_MOVE, x, y, 0u);
}

static void mb_click_(MbEnv_ *e, float x, float y)
{
    mb_move_(e, x, y);
    mb_ptr_(e, LNV_EVENT_POINTER_DOWN, x, y, LNV_BUTTON_LEFT);
    mb_ptr_(e, LNV_EVENT_POINTER_UP, x, y, LNV_BUTTON_LEFT);
}

static LnvRect mb_rect_(const MbEnv_ *e, LnvNode n)
{
    return lnv_node_window_bounds(e->ui, n);
}

static void mb_click_node_(MbEnv_ *e, LnvNode n)
{
    LnvRect r = mb_rect_(e, n);
    LNV_CHECK(n.id != 0u && r.w > 0.0f && r.h > 0.0f);
    mb_click_(e, r.x + r.w * 0.5f, r.y + r.h * 0.5f);
}

/* The bar's button `i` as assistive technology sees it. */
static bool mb_button_(const MbEnv_ *e, uint32_t i, LnvSemanticInfo *out)
{
    LnvSemanticId kids[40];
    uint32_t n = lnv_ui_semantic_children_ex(e->ui, lnv_semantic_id_node(e->bar), kids, 40u);
    memset(out, 0, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    return i < n && lnv_ui_semantic_info(e->ui, kids[i], out) == LNV_OK;
}

static uint32_t mb_button_count_(const MbEnv_ *e)
{
    return lnv_ui_semantic_children_ex(e->ui, lnv_semantic_id_node(e->bar), NULL, 0u);
}

static bool mb_is_open_(const MbEnv_ *e, uint32_t i)
{
    LnvSemanticInfo si;
    return mb_button_(e, i, &si) && (si.base.states & LNV_SEM_STATE_EXPANDED) != 0u;
}

static LnvVec2 mb_button_center_(const MbEnv_ *e, uint32_t i)
{
    LnvSemanticInfo si;
    LNV_CHECK(mb_button_(e, i, &si));
    return lnv_vec2(si.bounds_dip.x + si.bounds_dip.w * 0.5f, si.bounds_dip.y + si.bounds_dip.h * 0.5f);
}

static void mb_click_button_(MbEnv_ *e, uint32_t i)
{
    LnvVec2 c = mb_button_center_(e, i);
    mb_click_(e, c.x, c.y);
}

static uint32_t mb_popups_(const MbEnv_ *e)
{
    return (uint32_t)e->ui->popups.count;
}

static LnvNode mb_popup_(const MbEnv_ *e)
{
    LnvNode none = {0u};
    if (mb_popups_(e) == 0u) return none;
    return LNV_VEC_AT(&e->ui->popups, LnvUiPopupEntry_, mb_popups_(e) - 1u)->content;
}

/* Child `i` of the topmost menu. */
static LnvNode mb_item_(const MbEnv_ *e, uint32_t i)
{
    LnvNode c = lnv_node_first_child(e->ui, mb_popup_(e));
    while (i-- > 0u && c.id != 0u) c = lnv_node_next_sibling(e->ui, c);
    return c;
}

static uint32_t mb_item_count_(const MbEnv_ *e)
{
    uint32_t n = 0u;
    while (mb_item_(e, n).id != 0u) n++;
    return n;
}

static LnvSemanticInfo mb_item_info_(const MbEnv_ *e, uint32_t i)
{
    LnvSemanticInfo si;
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    LNV_CHECK_OK(lnv_ui_semantic_info(e->ui, lnv_semantic_id_node(mb_item_(e, i)), &si));
    return si;
}

static bool mb_item_is_(const MbEnv_ *e, uint32_t i, const char *name)
{
    LnvSemanticInfo si = mb_item_info_(e, i);
    return si.base.name != NULL && strcmp(si.base.name, name) == 0;
}

static bool mb_item_has_(const MbEnv_ *e, uint32_t i, uint32_t state)
{
    return (mb_item_info_(e, i).base.states & state) != 0u;
}

static uint64_t mb_focus_(const MbEnv_ *e)
{
    return lnv_ui_focused(e->ui).id;
}

static void mb_set_focus_(MbEnv_ *e, LnvNode n)
{
    LNV_CHECK_OK(lnv_node_focus(e->ui, n, LNV_FOCUS_PROGRAM));
    mb_pump_(e);
}

static LnvMenuModelItem mb_cmd_(const char *name)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_COMMAND;
    i.command_name = name;
    return i;
}

static LnvMenuModelItem mb_role_(uint32_t role, const char *name)
{
    LnvMenuModelItem i = mb_cmd_(name);
    i.role = role;
    return i;
}

static LnvMenuModelItem mb_sub_(const char *label, const LnvMenuModelItem *children, uint32_t count)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_SUBMENU;
    i.label_utf8 = label;
    i.children = children;
    i.child_count = count;
    return i;
}

static LnvMenuModelItem mb_sep_(void)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_SEPARATOR;
    return i;
}

static LnvCommand mb_command_(MbEnv_ *e, const char *name, const char *label, MbCount_ *count, LnvNode scope)
{
    LnvCommandDesc d = lnv_command_desc_default();
    LnvCommand c = {0u};
    d.name = name;
    d.label = label;
    d.execute = mb_run_;
    d.user = count;
    d.scope = scope;
    LNV_CHECK_OK(lnv_ui_command_create(e->ui, &d, &c));
    return c;
}

/* Column [ Panel of `top` DIP, MenuBar, TextField tf, Button btn, Panel scope [ TextField stf ] ] in 800 x 600.
 * "edit.comment" is bound to `scope`, everything else to the window. */
static void mb_init_(MbEnv_ *e, float top)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    LnvNode none = {0u}, pad = {0u};
    size_t size = 0u;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    memset(e, 0, sizeof(*e));
    e->w = 800.0f;
    e->h = 600.0f;
    e->ts = 1000 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&e->tr, NULL));
    cd = lnv_context_desc_default();
    cd.allocator = &e->tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &e->ctx));
    LNV_CHECK_OK(lnv_text_engine_create(e->ctx, NULL, &e->te));
    e->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &size);
    memset(&src, 0, sizeof(src));
    memset(&fcd, 0, sizeof(fcd));
    src.data = e->ttf;
    src.data_size = size;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_CHECK_OK(lnv_font_collection_create(e->te, &fcd, &e->fc));
    e->host.size = (uint32_t)sizeof(e->host);
    e->host.user = e;
    e->host.set_clipboard_text = mb_set_clip_;
    e->host.get_clipboard_text = mb_get_clip_;
    ud = lnv_ui_desc_default();
    ud.text = e->te;
    ud.fonts = e->fc;
    ud.host = &e->host;
    LNV_CHECK_OK(lnv_ui_create(e->ctx, &ud, &e->ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_COLUMN, &e->col));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_PANEL, &pad));
    LNV_CHECK_OK(lnv_node_set_length(e->ui, pad, LNV_PROP_HEIGHT, lnv_length_dp(top)));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_MENU_BAR, &e->bar));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_TEXT_FIELD, &e->tf));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_BUTTON, &e->btn));
    LNV_CHECK_OK(lnv_node_set_string(e->ui, e->btn, LNV_PROP_TEXT, "Btn"));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_PANEL, &e->scope));
    LNV_CHECK_OK(lnv_node_create(e->ui, LNV_WIDGET_TEXT_FIELD, &e->stf));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->scope, e->stf));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, pad));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, e->bar));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, e->tf));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, e->btn));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, e->scope));
    LNV_CHECK_OK(lnv_node_append(e->ui, lnv_ui_root(e->ui), e->col));
    e->c_save = mb_command_(e, "file.save", "&Save", &e->save, none);
    e->c_comment = mb_command_(e, "edit.comment", "Comment", &e->comment, e->scope);
    e->c_copy = mb_command_(e, "edit.copy", "Copy", &e->copy, none);
    e->c_go = mb_command_(e, "sub.go", "Sub Go", &e->go, none);
    {
        LnvCommandDesc d = lnv_command_desc_default();
        d.name = "view.wrap";
        d.label = "Wrap";
        d.execute = mb_run_;
        d.user = &e->wrap;
        d.checkable = true;
        d.checked = true;
        d.icon_name = "check";
        LNV_CHECK_OK(lnv_ui_command_create(e->ui, &d, &e->c_wrap));
    }
}

static void mb_bind_(MbEnv_ *e, const LnvMenuModelItem *tops, uint32_t count)
{
    LNV_CHECK_OK(lnv_menu_model_create(e->ctx, tops, count, &e->m));
    LNV_CHECK_OK(lnv_menu_bar_set_model(e->ui, e->bar, e->m));
    mb_pump_(e);
}

/* File: save, ---, More > sub.go, view.wrap | Edit: edit.comment, COPY edit.copy, SELECT_ALL | View: file.save */
static void mb_std_model_(MbEnv_ *e)
{
    LnvMenuModelItem sub, file[4], edit[3], view, tops[3];
    sub = mb_cmd_("sub.go");
    file[0] = mb_cmd_("file.save");
    file[1] = mb_sep_();
    file[2] = mb_sub_("More", &sub, 1u);
    file[3] = mb_cmd_("view.wrap");
    edit[0] = mb_cmd_("edit.comment");
    edit[1] = mb_role_(LNV_APP_MENU_ROLE_COPY, "edit.copy");
    edit[2] = mb_role_(LNV_APP_MENU_ROLE_SELECT_ALL, NULL);
    view = mb_cmd_("file.save");
    tops[0] = mb_sub_("&File", file, 4u);
    tops[1] = mb_sub_("&Edit", edit, 3u);
    tops[2] = mb_sub_("&View", &view, 1u);
    mb_bind_(e, tops, 3u);
}

static void mb_fini_(MbEnv_ *e)
{
    LnvAllocStats st;
    if (e->ui != NULL) lnv_ui_destroy(e->ui);
    lnv_menu_model_destroy(e->m);
    lnv_font_collection_release(e->fc);
    lnv_text_engine_destroy(e->te);
    free(e->ttf);
    lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

/* "hello" in the text field, selected and focused. */
static void mb_select_text_(MbEnv_ *e)
{
    LNV_CHECK_OK(lnv_node_set_string(e->ui, e->tf, LNV_PROP_TEXT, "hello"));
    mb_set_focus_(e, e->tf);
    mb_key_(e, (LnvKey)'a', LNV_MOD_PRIMARY);
    e->clip_sets = 0u;
    e->copy.n = 0u;
}

/* ==== Mouse ================================================================================== */

static void test_mb_mouse(void)
{
    MbEnv_ e;
    LnvVec2 c;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);

    /* The press does not take the focus from the editor; the command runs there, once. */
    mb_click_button_(&e, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK(mb_is_open_(&e, 0u));
    LNV_CHECK(mb_item_is_(&e, 0u, "Save"));
    mb_click_node_(&e, mb_item_(&e, 0u));
    LNV_CHECK_EQ_U64(e.save.n, 1u);
    LNV_CHECK_EQ_U64(e.save.focus.id, e.tf.id);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    /* A command bound to the panel of the editor is found from there. */
    mb_set_focus_(&e, e.stf);
    mb_click_button_(&e, 1u);
    LNV_CHECK(mb_item_is_(&e, 0u, "Comment"));
    LNV_CHECK(!mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    mb_click_node_(&e, mb_item_(&e, 0u));
    LNV_CHECK_EQ_U64(e.comment.n, 1u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.stf.id);
    mb_set_focus_(&e, e.tf);
    mb_click_button_(&e, 1u);
    LNV_CHECK(mb_item_is_(&e, 0u, "Comment"));
    LNV_CHECK(mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));

    /* With a menu open the pointer switches menus; a second press closes, a third opens. */
    c = mb_button_center_(&e, 0u);
    mb_move_(&e, c.x, c.y);
    LNV_CHECK(mb_is_open_(&e, 0u) && !mb_is_open_(&e, 1u));
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_click_button_(&e, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_click_button_(&e, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    /* A press on another button opens that one at once. */
    mb_ptr_(&e, LNV_EVENT_POINTER_DOWN, mb_button_center_(&e, 2u).x, c.y, LNV_BUTTON_LEFT);
    LNV_CHECK(mb_is_open_(&e, 2u));
    mb_ptr_(&e, LNV_EVENT_POINTER_UP, mb_button_center_(&e, 2u).x, c.y, LNV_BUTTON_LEFT);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* Only the left button opens. */
    mb_ptr_(&e, LNV_EVENT_POINTER_DOWN, c.x, c.y, LNV_BUTTON_MIDDLE);
    mb_ptr_(&e, LNV_EVENT_POINTER_UP, c.x, c.y, LNV_BUTTON_MIDDLE);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_ptr_(&e, LNV_EVENT_POINTER_DOWN, c.x, c.y, LNV_BUTTON_RIGHT);
    mb_ptr_(&e, LNV_EVENT_POINTER_UP, c.x, c.y, LNV_BUTTON_RIGHT);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_fini_(&e);
}

/* The bar need not be in the corner of the window. */
static void test_mb_offset(void)
{
    MbEnv_ e;
    LnvValue v;
    LnvSemanticInfo si;
    LnvRect bar, menu;
    LnvSemanticId hit;
    mb_init_(&e, 40.0f);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness.left = 100.0f;
    LNV_CHECK_OK(lnv_node_set(e.ui, e.bar, LNV_PROP_MARGIN, &v));
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);
    bar = mb_rect_(&e, e.bar);
    LNV_CHECK_NEAR(bar.x, 100.0f, 0.5f);
    LNV_CHECK_NEAR(bar.y, 40.0f, 0.5f);

    LNV_CHECK(mb_button_(&e, 1u, &si));
    LNV_CHECK_NEAR(si.bounds_dip.y, 40.0f, 0.5f);
    LNV_CHECK(si.bounds_dip.x > 100.0f + 10.0f);
    hit = lnv_ui_semantic_hit_test(e.ui, mb_button_center_(&e, 1u));
    LNV_CHECK_EQ_U64(hit.node.id, e.bar.id);
    LNV_CHECK_EQ_U64(hit.sub_id, 2u);

    mb_click_button_(&e, 1u);
    LNV_CHECK(mb_is_open_(&e, 1u));
    menu = mb_rect_(&e, mb_popup_(&e));
    LNV_CHECK_NEAR(menu.x, si.bounds_dip.x, 1.0f);
    LNV_CHECK_NEAR(menu.y, bar.y + bar.h, 1.0f);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* A bar that is higher than its buttons: the menu still hangs from the button. */
    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.bar, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    mb_pump_(&e);
    LNV_CHECK(mb_button_(&e, 0u, &si));
    mb_click_button_(&e, 0u);
    LNV_CHECK_NEAR(mb_rect_(&e, mb_popup_(&e)).y, si.bounds_dip.y + si.bounds_dip.h, 1.0f);
    mb_fini_(&e);
}

static void test_mb_rtl(void)
{
    MbEnv_ e;
    LnvSemanticInfo si;
    LnvRect menu;
    mb_init_(&e, 0.0f);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_DIRECTION, 2u));
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);
    LNV_CHECK(mb_button_(&e, 1u, &si));
    LNV_CHECK(si.bounds_dip.x > 400.0f);
    mb_click_button_(&e, 1u);
    menu = mb_rect_(&e, mb_popup_(&e));
    LNV_CHECK_NEAR(menu.x + menu.w, si.bounds_dip.x + si.bounds_dip.w, 1.0f);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* Left is forward, on the bar and in an open menu. */
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK(mb_is_open_(&e, 2u));
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_fini_(&e);
}

/* ==== Submenus =============================================================================== */

static void test_mb_submenu(void)
{
    uint32_t how;
    for (how = 0u; how < 3u; ++how) {
        MbEnv_ e;
        LnvRect r;
        uint32_t i;
        mb_init_(&e, 0.0f);
        mb_std_model_(&e);
        mb_set_focus_(&e, e.tf);
        mb_click_button_(&e, 0u);
        LNV_CHECK(mb_item_is_(&e, 2u, "More"));
        if (how == 0u) {
            r = mb_rect_(&e, mb_item_(&e, 2u));
            mb_move_(&e, r.x + 5.0f, r.y + 5.0f);
            for (i = 0u; i < 20u; ++i) mb_pump_(&e);
        } else if (how == 1u) {
            mb_click_node_(&e, mb_item_(&e, 2u));
        } else {
            mb_key_(&e, LNV_KEY_DOWN, 0u);
            mb_key_(&e, LNV_KEY_RIGHT, 0u);
        }
        LNV_CHECK_EQ_U64(mb_popups_(&e), 2u);
        LNV_CHECK(mb_is_open_(&e, 0u));
        LNV_CHECK(mb_item_is_(&e, 0u, "Sub Go"));
        if (how == 2u) mb_key_(&e, LNV_KEY_RETURN, 0u);
        else mb_click_node_(&e, mb_item_(&e, 0u));
        LNV_CHECK_EQ_U64(e.go.n, 1u);
        LNV_CHECK_EQ_U64(e.go.focus.id, e.tf.id);
        LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
        LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
        mb_fini_(&e);
    }
}

/* ==== Keyboard =============================================================================== */

static void test_mb_keys_in_dropdown(void)
{
    MbEnv_ e;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);

    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK(mb_is_open_(&e, 1u) && !mb_is_open_(&e, 0u));
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK(mb_is_open_(&e, 2u));   /* round the end */
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK(mb_is_open_(&e, 0u));

    /* The arrows belong to a submenu first. */
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 2u);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);   /* nothing more to open: the next menu */
    LNV_CHECK(mb_is_open_(&e, 1u));
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);

    /* Alt+letter and F10, also from a submenu. */
    mb_alt_letter_(&e, 'v');
    LNV_CHECK(mb_is_open_(&e, 2u));
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    mb_alt_letter_(&e, 'e');
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* A tap of Alt closes as well. */
    mb_alt_letter_(&e, 'f');
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Enter runs the item in the editor; Up starts from the end. */
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(e.save.n, 1u);
    LNV_CHECK_EQ_U64(e.save.focus.id, e.tf.id);
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, LNV_KEY_UP, 0u);
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(e.wrap.n, 1u);
    mb_fini_(&e);
}

static void test_mb_menu_mode(void)
{
    MbEnv_ e;
    LnvSemanticInfo si;
    LnvSemanticId f;
    LnvRect r;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);

    /* F10 enters and leaves; a held key does not flicker; Shift+F10 is the context menu key. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_push_key_(&e, LNV_EVENT_KEY_DOWN, MB_F10, 0u, 0u, true);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_push_key_(&e, LNV_EVENT_KEY_DOWN, MB_F10, LNV_MOD_SHIFT, 0u, false);
    mb_pump_(&e);
    LNV_CHECK(mb_focus_(&e) != e.bar.id);
    if (mb_popups_(&e) != 0u) mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* Assistive technology follows the selected menu. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    f = lnv_ui_semantic_focused(e.ui);
    LNV_CHECK(f.node.id == e.bar.id && f.sub_id == 1u);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    f = lnv_ui_semantic_focused(e.ui);
    LNV_CHECK(f.node.id == e.bar.id && f.sub_id == 2u);
    LNV_CHECK(mb_button_(&e, 1u, &si) && (si.base.states & LNV_SEM_STATE_FOCUSED) != 0u);
    LNV_CHECK(mb_button_(&e, 0u, &si) && (si.base.states & LNV_SEM_STATE_FOCUSED) == 0u);
    /* On the bar the letter is enough. */
    mb_key_(&e, (LnvKey)'v', 0u);
    LNV_CHECK(mb_is_open_(&e, 2u));
    mb_key_(&e, MB_F10, 0u);

    /* The mouse moves the selection but opens nothing before a press. */
    mb_key_(&e, MB_F10, 0u);
    mb_move_(&e, mb_button_center_(&e, 1u).x, 14.0f);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_key_(&e, MB_F10, 0u);
    mb_move_(&e, 700.0f, 500.0f);

    /* A press or Tab that leads elsewhere ends menu mode: the keys are for the new control. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    r = mb_rect_(&e, e.tf);
    mb_click_(&e, r.x + 20.0f, r.y + 5.0f);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_TAB, 0u);
    LNV_CHECK(mb_focus_(&e) != e.bar.id);
    mb_key_(&e, LNV_KEY_SPACE, 0u);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    /* So does a focus that the application moves: the next F10 enters again. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_set_focus_(&e, e.stf);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.stf.id);

    /* The bar is no Tab stop. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, LNV_KEY_TAB, LNV_MOD_SHIFT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.stf.id);
    mb_key_(&e, LNV_KEY_TAB, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Focused by the application it is in menu mode, not a dead end. */
    mb_set_focus_(&e, e.bar);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* With no focus before, there is none after. */
    {
        LnvNode none = {0u};
        mb_set_focus_(&e, none);
        mb_key_(&e, MB_F10, 0u);
        LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
        mb_key_(&e, LNV_KEY_ESCAPE, 0u);
        LNV_CHECK_EQ_U64(mb_focus_(&e), 0u);
    }
    mb_fini_(&e);
}

/* Presses on a ToolBar keep the focus; menu mode ends so that its command runs for the editor. */
static void test_mb_tool_bar_press(void)
{
    MbEnv_ e;
    LnvNode tb = {0u};
    LnvToolBarItemDesc it;
    LnvRect r;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, e.col, tb));
    memset(&it, 0, sizeof(it));
    it.kind = LNV_TOOLBAR_ITEM_COMMAND;
    it.command_name = "edit.comment";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &it, 1u));
    mb_pump_(&e);
    mb_set_focus_(&e, e.stf);
    mb_key_(&e, MB_F10, 0u);
    r = mb_rect_(&e, tb);
    mb_click_(&e, r.x + 12.0f, r.y + r.h * 0.5f);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.stf.id);
    LNV_CHECK_EQ_U64(e.comment.n, 1u);
    mb_fini_(&e);
}

static void test_mb_alt_tap(void)
{
    MbEnv_ e;
    LnvRect r;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    r = mb_rect_(&e, e.tf);

    mb_set_focus_(&e, e.tf);
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Alt+click. While the button is down Alt keeps repeating. */
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_click_(&e, r.x + 20.0f, r.y + 5.0f);
    mb_push_key_(&e, LNV_EVENT_KEY_DOWN, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT), LNV_MOD_ALT, LNV_SCANCODE_LALT, true);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_ptr_(&e, LNV_EVENT_POINTER_WHEEL, r.x + 20.0f, r.y + 5.0f, 0u);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Alt+letter that is no mnemonic. */
    mb_alt_letter_(&e, 'q');
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Alt+Tab: the system sends the release and then takes the focus away. */
    mb_event_(&e, LNV_EVENT_WINDOW_FOCUS_GAINED);
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_push_key_(&e, LNV_EVENT_KEY_UP, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT), 0u, LNV_SCANCODE_LALT, false);
    mb_event_(&e, LNV_EVENT_WINDOW_FOCUS_LOST);
    mb_pump_(&e);
    mb_event_(&e, LNV_EVENT_WINDOW_FOCUS_GAINED);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* The right Alt types characters: AltGr alone and AltGr+letter do nothing. */
    mb_alt_(&e, true, LNV_SCANCODE_RALT);
    mb_alt_(&e, false, LNV_SCANCODE_RALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_alt_(&e, true, LNV_SCANCODE_RALT);
    mb_key_(&e, (LnvKey)'f', LNV_MOD_ALT);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    /* Released inside a menu it must not block the mnemonics for good. */
    mb_click_button_(&e, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_alt_(&e, false, LNV_SCANCODE_RALT);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    /* Released in another window: the next key without Alt tells. */
    mb_alt_(&e, true, LNV_SCANCODE_RALT);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* An input method that is composing gets Alt+letter and Alt. */
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_EDITING;
        ev.timestamp_ns = e.ts + 1;
        ev.u.editing.text = "ni";
        ev.u.editing.cursor = 2;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
        mb_pump_(&e);
        LNV_CHECK(e.ui->ime_composing);
        mb_alt_letter_(&e, 'f');
        LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
        mb_alt_(&e, true, LNV_SCANCODE_LALT);
        mb_alt_(&e, false, LNV_SCANCODE_LALT);
        LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    }
    mb_fini_(&e);
}

/* ==== Closing ================================================================================ */

static void test_mb_escape(void)
{
    MbEnv_ e;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);

    /* Opened from the editor: Escape goes back there and menu mode is over. */
    mb_set_focus_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    LNV_CHECK(!mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* The next menu belongs to the editor the user is in now. */
    mb_set_focus_(&e, e.stf);
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    mb_click_node_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    mb_click_node_(&e, mb_item_(&e, 0u));
    LNV_CHECK_EQ_U64(e.save.n, 1u);
    LNV_CHECK_EQ_U64(e.save.focus.id, e.tf.id);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Opened from the bar: Escape goes one level up, a second one to the editor. */
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 3u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_fini_(&e);
}

static void test_mb_outside(void)
{
    MbEnv_ e;
    LnvVec2 c;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);

    mb_click_button_(&e, 0u);
    mb_click_(&e, 700.0f, 500.0f);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK(!mb_is_open_(&e, 0u));
    c = mb_button_center_(&e, 1u);
    mb_move_(&e, c.x, c.y);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);   /* the pointer alone opens nothing any more */
    mb_move_(&e, 700.0f, 500.0f);
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_click_button_(&e, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);   /* the first press works */
    mb_click_node_(&e, e.btn);              /* the press also reaches what is there */
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.btn.id);

    /* From the bar: a press outside leaves menu mode altogether. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    mb_ptr_(&e, LNV_EVENT_POINTER_DOWN, c.x, c.y, LNV_BUTTON_LEFT);
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_ptr_(&e, LNV_EVENT_POINTER_UP, c.x, c.y, LNV_BUTTON_LEFT);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* The application closes it. */
    mb_alt_letter_(&e, 'f');
    lnv_ui_close_popup(e.ui, mb_popup_(&e));
    mb_pump_(&e);
    LNV_CHECK(!mb_is_open_(&e, 0u));
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_fini_(&e);
}

static void test_mb_unavailable(void)
{
    MbEnv_ e;
    LnvNode dlg = {0u}, none = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);

    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.bar, LNV_PROP_VISIBILITY, 2u));
    mb_pump_(&e);
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.bar, LNV_PROP_VISIBILITY, 0u));
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, e.bar, LNV_PROP_ENABLED, false));
    mb_pump_(&e);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, e.bar, LNV_PROP_ENABLED, true));
    mb_pump_(&e);

    /* Hidden while its menu is open: the menu goes with it. */
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.bar, LNV_PROP_VISIBILITY, 2u));
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.bar, LNV_PROP_VISIBILITY, 0u));
    mb_pump_(&e);

    /* Behind a modal popup, also when nothing in it has the focus. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &dlg));
    pd.content = dlg;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(e.ui, &pd));
    mb_set_focus_(&e, none);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), 0u);
    lnv_ui_close_popup(e.ui, dlg);
    lnv_node_destroy(e.ui, dlg);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* A native menu took over (macOS). */
    mb_set_focus_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    lnv_menu_bar_set_native_hidden_(e.ui, e.bar, true);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    LNV_CHECK_NEAR(mb_rect_(&e, e.bar).h, 0.0f, 0.01f);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 0u);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, e.bar, LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU, false));
    mb_pump_(&e);
    LNV_CHECK_NEAR(mb_rect_(&e, e.bar).h, 28.0f, 0.5f);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_is_open_(&e, 0u));
    mb_fini_(&e);
}

/* ==== Items ================================================================================== */

static bool mb_item_bool_(const MbEnv_ *e, uint32_t i, LnvPropId prop)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(e->ui, mb_item_(e, i), prop, &v));
    return v.type == LNV_VALUE_BOOL && v.u.b;
}

static bool mb_item_str_is_(const MbEnv_ *e, uint32_t i, LnvPropId prop, const char *want)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(e->ui, mb_item_(e, i), prop, &v));
    return v.type == LNV_VALUE_STRING && v.u.str.len == strlen(want) && memcmp(v.u.str.ptr, want, v.u.str.len) == 0;
}

static void test_mb_items_follow_commands(void)
{
    MbEnv_ e;
    LnvNode none = {0u}, save, menu;
    uint32_t nodes;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);

    mb_alt_letter_(&e, 'f');
    menu = mb_popup_(&e);
    save = mb_item_(&e, 0u);
    nodes = e.ui->nodes.live_count_;
    LNV_CHECK(mb_item_is_(&e, 3u, "Wrap"));
    LNV_CHECK(mb_item_has_(&e, 3u, LNV_SEM_STATE_CHECKED));
    LNV_CHECK(mb_item_bool_(&e, 3u, LNV_PROP_CHECKABLE));
    LNV_CHECK(mb_item_str_is_(&e, 3u, LNV_PROP_ICON_NAME, "check"));
    LNV_CHECK(!mb_item_bool_(&e, 0u, LNV_PROP_CHECKABLE));

    /* Every change shows at once, in the same items. */
    LNV_CHECK_OK(lnv_ui_command_set_label(e.ui, e.c_save, "Sa&ve As"));
    mb_pump_(&e);
    LNV_CHECK(mb_item_is_(&e, 0u, "Save As"));
    lnv_ui_command_set_enabled(e.ui, e.c_save, false);
    mb_pump_(&e);
    LNV_CHECK(mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    lnv_ui_command_set_enabled(e.ui, e.c_save, true);
    mb_pump_(&e);
    LNV_CHECK(!mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    LNV_CHECK_OK(lnv_ui_command_set_checked(e.ui, e.c_wrap, false));
    mb_pump_(&e);
    LNV_CHECK(!mb_item_has_(&e, 3u, LNV_SEM_STATE_CHECKED));
    LNV_CHECK_OK(lnv_ui_command_set_checked(e.ui, e.c_wrap, true));
    mb_pump_(&e);
    LNV_CHECK(mb_item_has_(&e, 3u, LNV_SEM_STATE_CHECKED));
    lnv_ui_command_destroy(e.ui, e.c_save);
    mb_pump_(&e);
    LNV_CHECK(mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    e.c_save = mb_command_(&e, "file.save", "Again", &e.save, none);
    mb_pump_(&e);
    LNV_CHECK(mb_item_is_(&e, 0u, "Again"));
    LNV_CHECK(!mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    LNV_CHECK_EQ_U64(mb_popup_(&e).id, menu.id);
    LNV_CHECK_EQ_U64(mb_item_(&e, 0u).id, save.id);
    LNV_CHECK_EQ_U64(e.ui->nodes.live_count_, nodes);
    mb_click_node_(&e, mb_item_(&e, 0u));
    LNV_CHECK_EQ_U64(e.save.n, 1u);

    /* Greyed out when the menu opens, enabled while it is open. */
    lnv_ui_command_set_enabled(e.ui, e.c_save, false);
    mb_alt_letter_(&e, 'v');
    LNV_CHECK(mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    mb_click_node_(&e, mb_item_(&e, 0u));
    LNV_CHECK_EQ_U64(e.save.n, 1u);
    lnv_ui_command_set_enabled(e.ui, e.c_save, true);
    mb_pump_(&e);
    LNV_CHECK(!mb_item_has_(&e, 0u, LNV_SEM_STATE_DISABLED));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    /* Closed again it listens no longer. */
    LNV_CHECK_EQ_U64(e.ui->internal_cmd_listeners.count, 0u);
    mb_fini_(&e);
}

/* Opening a menu any number of times costs nothing in the end. */
static void test_mb_no_growth(void)
{
    MbEnv_ e;
    uint32_t i, nodes = 0u;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    mb_set_focus_(&e, e.tf);
    for (i = 0u; i < 60u; ++i) {
        mb_click_button_(&e, i % 3u);
        LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
        if ((i & 1u) != 0u) mb_key_(&e, LNV_KEY_ESCAPE, 0u);
        else mb_click_(&e, 700.0f, 500.0f);
        if (i == 5u) nodes = e.ui->nodes.live_count_;
    }
    LNV_CHECK_EQ_U64(e.ui->nodes.live_count_, nodes);
    mb_fini_(&e);
}

static void test_mb_separators_and_platforms(void)
{
    MbEnv_ e;
    LnvMenuModelItem f[13], top;
#if defined(_WIN32)
    const LnvMenuPlatformMask here = LNV_MENU_PLAT_WINDOWS;
#elif defined(__APPLE__)
    const LnvMenuPlatformMask here = LNV_MENU_PLAT_MACOS;
#else
    const LnvMenuPlatformMask here = LNV_MENU_PLAT_LINUX;
#endif
    mb_init_(&e, 0.0f);
    f[0] = mb_sep_();
    f[1] = mb_cmd_("file.save");
    f[2] = mb_sep_();
    f[3] = mb_role_(LNV_APP_MENU_ROLE_HIDE, NULL);
    f[4] = mb_role_(LNV_APP_MENU_ROLE_HIDE_OTHERS, NULL);
    f[5] = mb_role_(LNV_APP_MENU_ROLE_SHOW_ALL, NULL);
    f[6] = mb_sep_();
    f[7] = mb_sub_("Services", NULL, 0u);
    f[7].role = LNV_APP_MENU_ROLE_SERVICES;
    f[8] = mb_cmd_("sub.go");
    f[8].platform_mask = (LNV_MENU_PLAT_WINDOWS | LNV_MENU_PLAT_MACOS | LNV_MENU_PLAT_LINUX) & ~here;
    f[9] = mb_cmd_("view.wrap");
    f[9].platform_mask = here;
    f[10] = mb_sep_();
    f[11] = mb_sep_();
    f[12] = mb_sub_("Empty", NULL, 0u);
    top = mb_sub_("&File", f, 13u);
    mb_bind_(&e, &top, 1u);
    mb_set_focus_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_item_count_(&e), 5u);
    LNV_CHECK(mb_item_is_(&e, 0u, "Save"));
    LNV_CHECK_EQ_U64(lnv_node_widget(e.ui, mb_item_(&e, 1u)), LNV_WIDGET_MENU_SEPARATOR);
    LNV_CHECK(mb_item_is_(&e, 2u, "Wrap"));
    LNV_CHECK_EQ_U64(lnv_node_widget(e.ui, mb_item_(&e, 3u)), LNV_WIDGET_MENU_SEPARATOR);
    LNV_CHECK(mb_item_is_(&e, 4u, "Empty"));
    LNV_CHECK(mb_item_has_(&e, 4u, LNV_SEM_STATE_DISABLED));   /* nothing to open */
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    /* A separator at the end goes too. */
    top = mb_sub_("&File", f, 7u);
    LNV_CHECK_OK(lnv_menu_model_set_items(e.m, &top, 1u));
    mb_pump_(&e);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_item_count_(&e), 1u);
    mb_fini_(&e);
}

/* Every role that needs no command has a text. Without a command nothing on this system acts on it. */
static void test_mb_role_labels(void)
{
    static const uint32_t roles[] = {
        LNV_APP_MENU_ROLE_ABOUT, LNV_APP_MENU_ROLE_SETTINGS, LNV_APP_MENU_ROLE_QUIT, LNV_APP_MENU_ROLE_UNDO,
        LNV_APP_MENU_ROLE_REDO, LNV_APP_MENU_ROLE_CUT, LNV_APP_MENU_ROLE_COPY, LNV_APP_MENU_ROLE_PASTE,
        LNV_APP_MENU_ROLE_SELECT_ALL, LNV_APP_MENU_ROLE_MINIMIZE, LNV_APP_MENU_ROLE_ZOOM,
        LNV_APP_MENU_ROLE_CLOSE_WINDOW, LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN,
    };
    enum { N = sizeof(roles) / sizeof(roles[0]) };
    MbEnv_ e;
    LnvMenuModelItem f[N + 1], top;
    uint32_t i;
    mb_init_(&e, 0.0f);
    for (i = 0u; i < N; ++i) f[i] = mb_role_(roles[i], NULL);
    f[N] = mb_role_(LNV_APP_MENU_ROLE_QUIT, "file.save");
    top = mb_sub_("&File", f, N + 1u);
    mb_bind_(&e, &top, 1u);
    mb_set_focus_(&e, e.btn);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_item_count_(&e), N + 1u);
    for (i = 0u; i < N; ++i) {
        LnvSemanticInfo si = mb_item_info_(&e, i);
        LNV_CHECK(si.base.name != NULL && si.base.name[0] != '\0');
        LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) != 0u);
    }
    LNV_CHECK(mb_item_is_(&e, 2u, "Quit"));
    LNV_CHECK(mb_item_is_(&e, N, "Save"));   /* the label of its command comes first */
    mb_click_node_(&e, mb_item_(&e, N));
    LNV_CHECK_EQ_U64(e.save.n, 1u);
    /* In a text field the edit roles work without a command. */
    mb_set_focus_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_item_has_(&e, 2u, LNV_SEM_STATE_DISABLED));
    for (i = 3u; i < 9u; ++i) LNV_CHECK(!mb_item_has_(&e, i, LNV_SEM_STATE_DISABLED));
    mb_fini_(&e);
}

/* Edit > Copy: the text control first, then the command, never both. */
static void test_mb_edit_roles(void)
{
    MbEnv_ e;
    uint32_t i;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);

    mb_select_text_(&e);
    mb_click_button_(&e, 1u);
    mb_click_node_(&e, mb_item_(&e, 1u));
    LNV_CHECK_EQ_U64(e.clip_sets, 1u);
    LNV_CHECK(strcmp(e.clip, "hello") == 0);
    LNV_CHECK_EQ_U64(e.copy.n, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* The state of the command does not matter to the field, not even when it changes in the open menu. */
    lnv_ui_command_set_enabled(e.ui, e.c_copy, false);
    mb_select_text_(&e);
    mb_alt_letter_(&e, 'e');
    LNV_CHECK(!mb_item_has_(&e, 1u, LNV_SEM_STATE_DISABLED));
    LNV_CHECK_OK(lnv_ui_command_set_label(e.ui, e.c_copy, "Copy It"));
    mb_pump_(&e);
    LNV_CHECK(mb_item_is_(&e, 1u, "Copy It"));
    LNV_CHECK(!mb_item_has_(&e, 1u, LNV_SEM_STATE_DISABLED));
    mb_click_node_(&e, mb_item_(&e, 1u));
    LNV_CHECK_EQ_U64(e.clip_sets, 1u);
    LNV_CHECK_EQ_U64(e.copy.n, 0u);
    lnv_ui_command_set_enabled(e.ui, e.c_copy, true);

    /* Nothing selected: the field has no use for it and the command runs once, whether or not it has a shortcut. */
    for (i = 0u; i < 2u; ++i) {
        if (i == 1u) {
            LnvCommandDesc d = lnv_command_desc_default();
            lnv_ui_command_destroy(e.ui, e.c_copy);
            d.name = "edit.copy";
            d.label = "Copy";
            d.execute = mb_run_;
            d.user = &e.copy;
            d.shortcut.key = (LnvKey)'c';
            d.shortcut.mods = LNV_MOD_PRIMARY;
            LNV_CHECK_OK(lnv_ui_command_create(e.ui, &d, &e.c_copy));
        }
        mb_select_text_(&e);
        mb_key_(&e, LNV_KEY_END, 0u);
        mb_alt_letter_(&e, 'e');
        mb_click_node_(&e, mb_item_(&e, 1u));
        mb_pump_(&e);
        LNV_CHECK_EQ_U64(e.copy.n, 1u);
        LNV_CHECK_EQ_U64(e.clip_sets, 0u);
        /* With a selection it is the field's alone. */
        mb_select_text_(&e);
        mb_alt_letter_(&e, 'e');
        mb_click_node_(&e, mb_item_(&e, 1u));
        mb_pump_(&e);
        LNV_CHECK_EQ_U64(e.copy.n, 0u);
        LNV_CHECK_EQ_U64(e.clip_sets, 1u);
    }

    /* On another control it is an ordinary command. */
    mb_select_text_(&e);
    mb_set_focus_(&e, e.btn);
    mb_alt_letter_(&e, 'e');
    mb_click_node_(&e, mb_item_(&e, 1u));
    LNV_CHECK_EQ_U64(e.copy.n, 1u);
    LNV_CHECK_EQ_U64(e.clip_sets, 0u);
    lnv_ui_command_set_enabled(e.ui, e.c_copy, false);
    mb_alt_letter_(&e, 'e');
    LNV_CHECK(mb_item_has_(&e, 1u, LNV_SEM_STATE_DISABLED));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* Select All needs no command at all. */
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, LNV_KEY_END, 0u);
    mb_alt_letter_(&e, 'e');
    mb_click_node_(&e, mb_item_(&e, 2u));
    mb_key_(&e, (LnvKey)'c', LNV_MOD_PRIMARY);
    LNV_CHECK_EQ_U64(e.clip_sets, 1u);
    mb_fini_(&e);
}

/* ==== Widgets of the application (RFC-0043 §10.3) ============================================ */

static struct {
    uint32_t keys, other;       /* key presses, and those that are not a key of the edit menu */
    LnvKey key;
    bool takes, ends;           /* has a use for it; destroys itself */
} g_mb_own;

static bool mb_own_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    if (ev->type != LNV_UI_EVENT_KEY_DOWN) return false;
    if (ev->input->u.key.key != (LnvKey)'c' && ev->input->u.key.key != (LnvKey)'a') return false;
    if (ev->input->u.key.mods != LNV_MOD_PRIMARY || ev->phase != LNV_PHASE_TARGET || ev->target.id != self->node.id ||
        ev->current.id != self->node.id) {
        g_mb_own.other++;
    }
    g_mb_own.keys++;
    g_mb_own.key = ev->input->u.key.key;
    if (g_mb_own.ends) lnv_node_destroy(self->ui, self->node);
    return g_mb_own.takes;
}
static bool mb_own_deaf_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    return false;
}

/* A focusable node of a new class of the application. */
static LnvNode mb_own_(MbEnv_ *e, const char *name, const char *base, uint32_t flags,
                       bool (*event)(const LnvWidgetSelf *, LnvUiEvent *))
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    cb.event = event;
    d.name = name;
    if (base != NULL) d.base = base;
    d.flags = flags;
    d.focusable = true;
    if (event != NULL) d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(e->ui, &d, &id));
    LNV_CHECK_OK(lnv_node_create(e->ui, id, &n));
    LNV_CHECK_OK(lnv_node_set_length(e->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, n));
    mb_pump_(e);
    return n;
}
/* Chooses item `i` of the Edit menu while `n` has the focus. */
static void mb_own_choose_(MbEnv_ *e, LnvNode n, uint32_t i)
{
    g_mb_own.keys = 0u;
    e->copy.n = 0u;
    mb_set_focus_(e, n);
    mb_click_button_(e, 1u);
    mb_click_node_(e, mb_item_(e, i));
    mb_pump_(e);
    if (mb_popups_(e) > 0u) mb_key_(e, LNV_KEY_ESCAPE, 0u); /* it was grey */
    LNV_CHECK_EQ_U64(g_mb_own.other, 0u);
}
static bool mb_own_grey_(MbEnv_ *e, LnvNode n, uint32_t i)
{
    bool grey;
    mb_set_focus_(e, n);
    mb_click_button_(e, 1u);
    grey = mb_item_has_(e, i, LNV_SEM_STATE_DISABLED);
    mb_key_(e, LNV_KEY_ESCAPE, 0u);
    return grey;
}

static void test_mb_own_widgets(void)
{
    MbEnv_ e;
    LnvNode own, child, mark, deaf;
    LnvCommand here;
    int i;
    memset(&g_mb_own, 0, sizeof(g_mb_own));
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    own = mb_own_(&e, "MbOwn", NULL, 0u, mb_own_event_);
    child = mb_own_(&e, "MbChild", "MbOwn", 0u, NULL);
    mark = mb_own_(&e, "MbMark", "Button", LNV_WIDGET_CLASS_EXTENDS_BASE, NULL);
    deaf = mb_own_(&e, "MbDeaf", NULL, 0u, mb_own_deaf_);

    /* It is asked first, and the command runs if it has no use for it: once, and also for a class that is made from it. */
    for (i = 0; i < 2; ++i) {
        const LnvNode n = i == 0 ? own : child;
        g_mb_own.takes = true;
        mb_own_choose_(&e, n, 1u);
        LNV_CHECK(g_mb_own.keys == 1u && g_mb_own.key == (LnvKey)'c' && e.copy.n == 0u);
        LNV_CHECK_EQ_U64(mb_focus_(&e), n.id);
        g_mb_own.takes = false;
        mb_own_choose_(&e, n, 1u);
        LNV_CHECK(g_mb_own.keys == 1u && e.copy.n == 1u);
        /* Without a command it is its alone. */
        LNV_CHECK(!mb_own_grey_(&e, n, 2u));
        mb_own_choose_(&e, n, 2u);
        LNV_CHECK(g_mb_own.keys == 1u && g_mb_own.key == (LnvKey)'a' && e.copy.n == 0u);
    }
    /* What is not in the edit menu is not for it. */
    LNV_CHECK(mb_own_grey_(&e, own, 0u));
    /* Of one that has no `event` of its own nothing changes: only the command. */
    LNV_CHECK(!mb_own_grey_(&e, mark, 1u) && mb_own_grey_(&e, mark, 2u));
    mb_own_choose_(&e, mark, 1u);
    LNV_CHECK(g_mb_own.keys == 0u && e.copy.n == 1u);
    /* Whether one has a use for it cannot be known before it is asked. */
    LNV_CHECK(!mb_own_grey_(&e, deaf, 2u));

    /* The application has said that it cannot be done now: grey, and nobody is asked. */
    g_mb_own.takes = true;
    lnv_ui_command_set_enabled(e.ui, e.c_copy, false);
    LNV_CHECK(mb_own_grey_(&e, own, 1u));
    mb_own_choose_(&e, own, 1u);
    LNV_CHECK(g_mb_own.keys == 0u && e.copy.n == 0u);
    /* It follows the command while the menu is open. */
    mb_set_focus_(&e, own);
    mb_click_button_(&e, 1u);
    lnv_ui_command_set_enabled(e.ui, e.c_copy, true);
    mb_pump_(&e);
    LNV_CHECK(!mb_item_has_(&e, 1u, LNV_SEM_STATE_DISABLED));
    lnv_ui_command_set_enabled(e.ui, e.c_copy, false);
    mb_pump_(&e);
    LNV_CHECK(mb_item_has_(&e, 1u, LNV_SEM_STATE_DISABLED));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    /* The way around it: a command of the same name on the widget. */
    here = mb_command_(&e, "edit.copy", "Copy", &e.copy, own);
    LNV_CHECK(!mb_own_grey_(&e, own, 1u) && mb_own_grey_(&e, child, 1u));
    mb_own_choose_(&e, own, 1u);
    LNV_CHECK(g_mb_own.keys == 1u && e.copy.n == 0u);
    g_mb_own.takes = false;
    mb_own_choose_(&e, own, 1u);
    LNV_CHECK(g_mb_own.keys == 1u && e.copy.n == 1u);
    lnv_ui_command_destroy(e.ui, here);
    /* No command of that name anywhere, and then not even a use for it. */
    lnv_ui_command_destroy(e.ui, e.c_copy);
    e.c_copy.id = 0u;
    mb_pump_(&e);
    LNV_CHECK(!mb_own_grey_(&e, own, 1u) && mb_own_grey_(&e, mark, 1u));
    mb_own_choose_(&e, own, 1u);
    LNV_CHECK(g_mb_own.keys == 1u && e.copy.n == 0u);
    /* Not if it has been disabled while the menu was open. */
    mb_set_focus_(&e, own);
    g_mb_own.keys = 0u;
    mb_click_button_(&e, 1u);
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, own, LNV_PROP_ENABLED, false));
    mb_click_node_(&e, mb_item_(&e, 1u));
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(g_mb_own.keys, 0u);
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, own, LNV_PROP_ENABLED, true));
    mb_pump_(&e);
    /* It can be gone afterwards. */
    g_mb_own.ends = true;
    mb_own_choose_(&e, own, 1u);
    LNV_CHECK(g_mb_own.keys == 1u && lnv_node_widget(e.ui, own) == 0u);
    mb_fini_(&e);
}

/* The way from the native menu of macOS: the widget, else the command, once. */
static void test_mb_own_widgets_native(void)
{
    MbEnv_ e;
    LnvNode own;
    memset(&g_mb_own, 0, sizeof(g_mb_own));
    mb_init_(&e, 0.0f);
    own = mb_own_(&e, "MbOwn", NULL, 0u, mb_own_event_);
    mb_set_focus_(&e, own);
    g_mb_own.takes = true;
    lnv_w_menu_bar_edit_role_(e.ui, LNV_APP_MENU_ROLE_COPY, e.c_copy);
    LNV_CHECK(g_mb_own.keys == 1u && e.copy.n == 0u && g_mb_own.other == 0u);
    g_mb_own.takes = false;
    lnv_w_menu_bar_edit_role_(e.ui, LNV_APP_MENU_ROLE_COPY, e.c_copy);
    LNV_CHECK(g_mb_own.keys == 2u && e.copy.n == 1u && g_mb_own.other == 0u);
    mb_fini_(&e);
}

/* ==== Narrow and low windows ================================================================= */

static void test_mb_overflow(void)
{
    static const char *const names[10] = {"&File", "&Edit", "&Selection", "&View", "&Navigate",
                                          "&Debug", "&Terminal", "&Window", "T&ools", "&Help"};
    MbEnv_ e;
    LnvMenuModelItem items[2], tops[10];
    LnvSemanticInfo si;
    LnvRect more;
    uint32_t i, shown;
    mb_init_(&e, 0.0f);
    items[0] = mb_cmd_("sub.go");
    items[1] = mb_cmd_("file.save");
    for (i = 0u; i < 10u; ++i) tops[i] = mb_sub_(names[i], &items[i & 1u], 1u);
    e.w = 1600.0f;
    mb_bind_(&e, tops, 10u);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 10u);
    e.w = 300.0f;
    mb_pump_(&e);
    mb_set_focus_(&e, e.tf);

    memset(&si, 0, sizeof(si));
    shown = mb_button_count_(&e) - 1u;
    LNV_CHECK(shown >= 2u && shown < 9u);
    for (i = 0u; i <= shown; ++i) {
        LNV_CHECK(mb_button_(&e, i, &si));
        LNV_CHECK(si.bounds_dip.x >= -0.01f && si.bounds_dip.x + si.bounds_dip.w <= 300.01f);
        LNV_CHECK_EQ_U64(si.set_size, shown + 1u);
        LNV_CHECK_EQ_U64(si.pos_in_set, i + 1u);
    }
    LNV_CHECK(strcmp(si.base.name, "More menus") == 0);
    more = si.bounds_dip;
    LNV_CHECK_EQ_U64(lnv_ui_semantic_hit_test(e.ui, mb_button_center_(&e, shown)).sub_id, MB_MORE_SUB_ID);

    /* The mouse reaches every menu. */
    for (i = 0u; i < 10u; ++i) {
        uint32_t before = (i & 1u) != 0u ? e.save.n : e.go.n;
        mb_click_button_(&e, i < shown ? i : shown);
        if (i >= shown) {
            LNV_CHECK_EQ_U64(mb_item_count_(&e), 10u - shown);
            mb_click_node_(&e, mb_item_(&e, i - shown));
            LNV_CHECK_EQ_U64(mb_popups_(&e), 2u);
            LNV_CHECK(mb_is_open_(&e, shown));
        }
        mb_click_node_(&e, mb_item_(&e, 0u));
        LNV_CHECK_EQ_U64((i & 1u) != 0u ? e.save.n : e.go.n, before + 1u);
        LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
        LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    }

    /* Alt+letter opens a hidden menu itself, under the button that holds it. */
    mb_alt_letter_(&e, 'h');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK_EQ_U64(mb_item_count_(&e), 1u);
    LNV_CHECK(mb_item_is_(&e, 0u, "Save"));
    LNV_CHECK(mb_is_open_(&e, shown));
    {
        LnvRect p = mb_rect_(&e, mb_popup_(&e));
        LNV_CHECK_NEAR(p.y, more.y + more.h, 1.0f);
        LNV_CHECK_NEAR(p.x, fminf(more.x, 300.0f - p.w), 1.0f);
    }
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK(mb_is_open_(&e, 0u));

    /* The button is one stop for the arrows, at the end. */
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK(mb_is_open_(&e, shown));
    LNV_CHECK_EQ_U64(mb_item_count_(&e), 10u - shown);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK(mb_is_open_(&e, shown - 1u));
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_LEFT, 0u);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, MB_MORE_SUB_ID);
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 1u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);

    /* A menu whose button moves away does not stay behind. */
    mb_click_button_(&e, shown);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    e.w = 1600.0f;
    mb_pump_(&e);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 10u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* No room for a single menu: they are all behind the button. RTL has it on the left. */
    e.w = 60.0f;
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_DIRECTION, 2u));
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 1u);
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK_EQ_U64(mb_item_count_(&e), 10u);
    mb_key_(&e, MB_F10, 0u);
    e.w = 300.0f;
    mb_pump_(&e);
    LNV_CHECK(mb_button_(&e, mb_button_count_(&e) - 1u, &si));
    LNV_CHECK(si.bounds_dip.x < 100.0f);
    mb_fini_(&e);
}

static void test_mb_long_dropdown(void)
{
    MbEnv_ e;
    LnvMenuModelItem items[60], top;
    LnvRect bar, menu, last;
    uint32_t i;
    mb_init_(&e, 0.0f);
    for (i = 0u; i < 60u; ++i) items[i] = mb_cmd_("file.save");
    items[59] = mb_cmd_("sub.go");
    top = mb_sub_("&File", items, 60u);
    mb_bind_(&e, &top, 1u);
    mb_set_focus_(&e, e.tf);
    mb_click_button_(&e, 0u);
    bar = mb_rect_(&e, e.bar);
    menu = mb_rect_(&e, mb_popup_(&e));
    LNV_CHECK(menu.y >= bar.y + bar.h - 0.5f);
    LNV_CHECK(menu.y + menu.h <= e.h + 0.5f);
    mb_key_(&e, LNV_KEY_END, 0u);
    mb_pump_(&e);
    last = mb_rect_(&e, mb_item_(&e, 59u));
    LNV_CHECK(last.y >= menu.y && last.y + last.h <= menu.y + menu.h + 0.5f);
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(e.go.n, 1u);
    mb_fini_(&e);
}

/* ==== Model ================================================================================== */

static void test_mb_model_switch(void)
{
    MbEnv_ e;
    LnvMenuModel *other = NULL;
    LnvMenuModelItem item, tops[2];
    LnvSemanticInfo si;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    item = mb_cmd_("sub.go");
    tops[0] = mb_sub_("&New", &item, 1u);
    tops[1] = mb_sub_("&Old", &item, 1u);
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, tops, 1u, &other));

    /* A change closes the menu that shows the old items and gives the focus back, also in menu mode. */
    mb_set_focus_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, e.bar, other));
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 1u);
    LNV_CHECK(mb_button_(&e, 0u, &si) && strcmp(si.base.name, "New") == 0);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_OK(lnv_menu_model_set_items(other, tops, 2u));
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 2u);
    mb_alt_letter_(&e, 'n');
    LNV_CHECK_OK(lnv_menu_model_set_items(other, tops, 1u));
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* The bar no longer looks at the model it had before. */
    mb_alt_letter_(&e, 'n');
    LNV_CHECK_OK(lnv_menu_model_set_items(e.m, tops, 2u));
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    lnv_menu_model_destroy(e.m);
    e.m = NULL;
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    lnv_menu_model_destroy(other);
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_fini_(&e);
}

static void test_mb_model_limits(void)
{
    MbEnv_ e;
    static LnvMenuModelItem items[LNV_MENU_MODEL_MAX_ITEMS];
    LnvMenuModelItem top, two[2];
    LnvMenuModel *m = NULL;
    uint32_t i;
    mb_init_(&e, 0.0f);
    for (i = 0u; i < LNV_MENU_MODEL_MAX_ITEMS; ++i) items[i] = mb_cmd_("a");
    top = mb_sub_("X", items, LNV_MENU_MODEL_MAX_ITEMS - 1u);   /* the menu itself is one */
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, &top, 1u, &m));
    top.child_count = LNV_MENU_MODEL_MAX_ITEMS;
    LNV_CHECK_EQ_INT(lnv_menu_model_set_items(m, &top, 1u), LNV_ERR_LIMIT_EXCEEDED);
    /* Huge submenu child_count must be rejected before allocating (KI-1280). */
    {
        LnvMenuModel *bad = NULL;
        LnvMenuModelItem huge = mb_sub_("Huge", items, 100000000u);
        LnvAllocStats st_before, st_after;
        lnv_tracking_allocator_stats(&e.tr, &st_before);
        LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &huge, 1u, &bad), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(bad == NULL);
        lnv_tracking_allocator_stats(&e.tr, &st_after);
        LNV_CHECK_EQ_U64(st_after.failed_count, st_before.failed_count);
        LNV_CHECK(st_after.peak_bytes <= st_before.peak_bytes + 4096u);
        huge.child_count = UINT32_MAX;
        LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &huge, 1u, &bad), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(bad == NULL);
        lnv_tracking_allocator_stats(&e.tr, &st_after);
        LNV_CHECK_EQ_U64(st_after.failed_count, st_before.failed_count);
        LNV_CHECK(st_after.peak_bytes <= st_before.peak_bytes + 4096u);
    }
    two[0] = mb_sub_("H", NULL, 0u);
    two[0].role = LNV_APP_MENU_ROLE_HELP_MENU;
    two[1] = two[0];
    LNV_CHECK_EQ_INT(lnv_menu_model_set_items(m, two, 2u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_menu_model_set_items(m, two, 1u));
    lnv_menu_model_destroy(m);
    mb_fini_(&e);
}

/* ==== User code at the worst moment ========================================================== */

typedef struct MbTrap_ {
    MbEnv_ *e;
    uint32_t what;
    uint32_t fired;
    LnvNode bar2;
} MbTrap_;

enum {
    MB_DO_DESTROY_BAR = 1,
    MB_DO_DESTROY_MODEL,
    MB_DO_SET_ITEMS,
    MB_DO_UNBIND,
    MB_DO_DESTROY_COMMAND,
    MB_DO_DESTROY_BAR2,
    MB_DO_COUNT
};

static void mb_trap_spring_(MbTrap_ *t)
{
    MbEnv_ *e = t->e;
    uint32_t what = t->what;
    t->what = 0u;
    if (what == 0u) return;
    t->fired++;
    if (what == MB_DO_DESTROY_BAR) lnv_node_destroy(e->ui, e->bar);
    if (what == MB_DO_DESTROY_MODEL) {
        LnvMenuModel *m = e->m;
        e->m = NULL;
        lnv_menu_model_destroy(m);
    }
    if (what == MB_DO_SET_ITEMS && e->m != NULL) {
        LnvMenuModelItem top = mb_sub_("Zed", NULL, 0u);
        (void)lnv_menu_model_set_items(e->m, &top, 1u);
    }
    if (what == MB_DO_UNBIND) (void)lnv_menu_bar_set_model(e->ui, e->bar, NULL);
    if (what == MB_DO_DESTROY_COMMAND) lnv_ui_command_destroy(e->ui, e->c_save);
    if (what == MB_DO_DESTROY_BAR2) lnv_node_destroy(e->ui, t->bar2);
}

static void mb_trap_focus_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    mb_trap_spring_((MbTrap_ *)user);
}

static void mb_trap_command_(void *user)
{
    mb_trap_spring_((MbTrap_ *)user);
}

/* Each way in which the bar gives the focus back or runs a command, with each thing an application may do then.
 * The two bars share the model. Under ASan this finds the uses of a freed bar or model. */
static void test_mb_reentrancy(void)
{
    uint32_t way, what, sprung = 0u;
    for (way = 0u; way < 12u; ++way) {
        for (what = 1u; what < MB_DO_COUNT; ++what) {
            MbEnv_ e;
            MbTrap_ t;
            LnvMenuModelItem top = mb_sub_("&New", NULL, 0u);
            mb_init_(&e, 0.0f);
            mb_std_model_(&e);
            memset(&t, 0, sizeof(t));
            t.e = &e;
            LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_MENU_BAR, &t.bar2));
            LNV_CHECK_OK(lnv_node_append(e.ui, e.col, t.bar2));
            LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, t.bar2, e.m));
            LNV_CHECK_OK(lnv_node_on(e.ui, e.tf, LNV_UI_EVENT_FOCUS_GAINED, 0u, mb_trap_focus_cb_, &t, NULL));
            mb_pump_(&e);
            mb_set_focus_(&e, e.tf);
            if (way == 4u) mb_key_(&e, MB_F10, 0u);
            else mb_alt_letter_(&e, 'f');
            LNV_CHECK(way == 4u || mb_popups_(&e) == 1u);
            t.what = what;
            switch (way) {
            case 0u:
                {
                    LnvSemanticId kids[4];
                    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(e.bar), kids, 4u), 3u);
                    LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, kids[0], LNV_SEM_ACTION_COLLAPSE, NULL));
                }
                break;
            case 1u: LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, e.bar, NULL)); break;
            case 2u: LNV_CHECK_OK(lnv_menu_model_set_items(e.m, &top, 1u)); break;
            case 3u:
            case 4u: mb_key_(&e, LNV_KEY_ESCAPE, 0u); break;
            case 5u: mb_key_(&e, LNV_KEY_RETURN, 0u); break;
            case 6u: mb_key_(&e, LNV_KEY_RIGHT, 0u); break;
            case 7u:
                {
                    LnvMenuModel *m = e.m;
                    e.m = NULL;
                    lnv_menu_model_destroy(m);
                }
                break;
            case 8u: lnv_node_destroy(e.ui, e.bar); break;
            case 9u: lnv_menu_bar_set_native_hidden_(e.ui, e.bar, true); break;
            case 10u:
                {
                    /* From one menu to the next, not from inside an event handler. */
                    LnvSemanticId kids[4];
                    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(e.bar), kids, 4u), 3u);
                    (void)lnv_ui_semantic_action_ex(e.ui, kids[1], LNV_SEM_ACTION_EXPAND, NULL);
                }
                break;
            default: mb_click_(&e, 700.0f, 500.0f); break;
            }
            mb_pump_(&e);
            mb_pump_(&e);
            sprung += t.fired;
            mb_fini_(&e);
        }
    }
    LNV_CHECK(sprung >= 50u);
}

/* A click whose way back to the editor replaces the model still runs what the user chose. */
static void test_mb_click_while_model_changes(void)
{
    MbEnv_ e;
    MbTrap_ t;
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    memset(&t, 0, sizeof(t));
    t.e = &e;
    LNV_CHECK_OK(lnv_node_on(e.ui, e.tf, LNV_UI_EVENT_FOCUS_GAINED, 0u, mb_trap_focus_cb_, &t, NULL));
    mb_set_focus_(&e, e.tf);
    mb_alt_letter_(&e, 'f');
    t.what = MB_DO_SET_ITEMS;
    mb_click_node_(&e, mb_item_(&e, 0u));
    LNV_CHECK_EQ_U64(t.fired, 1u);
    LNV_CHECK_EQ_U64(e.save.n, 1u);
    LNV_CHECK_EQ_U64(mb_button_count_(&e), 1u);
    mb_fini_(&e);
}

static void test_mb_command_destroys(void)
{
    uint32_t what;
    for (what = 1u; what < MB_DO_COUNT; ++what) {
        MbEnv_ e;
        MbTrap_ t;
        mb_init_(&e, 0.0f);
        mb_std_model_(&e);
        memset(&t, 0, sizeof(t));
        t.e = &e;
        t.what = what;
        e.save.then = mb_trap_command_;
        e.save.user = &t;
        mb_set_focus_(&e, e.tf);
        mb_alt_letter_(&e, 'f');
        mb_key_(&e, LNV_KEY_RETURN, 0u);
        LNV_CHECK_EQ_U64(e.save.n, 1u);
        LNV_CHECK_EQ_U64(t.fired, 1u);
        mb_pump_(&e);
        mb_fini_(&e);
    }
}

/* Two bars take turns, and only one of them answers a key. */
static void test_mb_two_bars(void)
{
    MbEnv_ e;
    LnvNode b2 = {0u};
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_MENU_BAR, &b2));
    LNV_CHECK_OK(lnv_node_append(e.ui, e.col, b2));
    LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, b2, e.m));
    mb_pump_(&e);
    mb_set_focus_(&e, e.tf);
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    lnv_node_destroy(e.ui, e.bar);
    mb_pump_(&e);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    lnv_node_destroy(e.ui, b2);   /* its open menu goes with it, the focus back */
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_fini_(&e);
}

/* ==== Out of memory ========================================================================== */

static void test_mb_oom_open(void)
{
    int64_t k;
    uint32_t failed = 0u, opened = 0u;
    for (k = 0; k < 400 && opened < 3u; ++k) {
        MbEnv_ e;
        uint32_t nodes;
        mb_init_(&e, 0.0f);
        mb_std_model_(&e);
        mb_set_focus_(&e, e.tf);
        nodes = e.ui->nodes.live_count_;
        lnv_tracking_allocator_fail_after(&e.tr, k);
        {
            LnvSemanticId kids[4];
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(e.bar), kids, 4u), 3u);
            (void)lnv_ui_semantic_action_ex(e.ui, kids[0], LNV_SEM_ACTION_EXPAND, NULL);
        }
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        mb_pump_(&e);
        if (mb_popups_(&e) == 0u) {
            /* Nothing open means nothing left behind: no menu mode, no nodes. */
            failed++;
            LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
            LNV_CHECK_EQ_U64(e.ui->nodes.live_count_, nodes);
            mb_key_(&e, LNV_KEY_DOWN, 0u);
            LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
            mb_set_focus_(&e, e.stf);
            mb_key_(&e, MB_F10, 0u);
            LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
            mb_key_(&e, MB_F10, 0u);
            LNV_CHECK_EQ_U64(mb_focus_(&e), e.stf.id);
        } else {
            opened++;
            LNV_CHECK_EQ_U64(mb_item_count_(&e), 4u);
            LNV_CHECK(mb_item_is_(&e, 3u, "Wrap"));
            mb_key_(&e, LNV_KEY_DOWN, 0u);
            mb_key_(&e, LNV_KEY_RIGHT, 0u);
            LNV_CHECK_EQ_U64(mb_popups_(&e), 2u);
        }
        mb_fini_(&e);
    }
    LNV_CHECK(failed >= 10u);
    LNV_CHECK_EQ_U64(opened, 3u);
}

/* A bar that could not subscribe to the keys of the window is not created. */
static void test_mb_oom_create(void)
{
    int64_t k;
    uint32_t failed = 0u, left;
    /* The table of subscriptions grows by 256: with `left` places in it, one of the bar's four handlers may fail. */
    for (left = 0u; left < 4u; ++left) {
        for (k = 0; k < 40; ++k) {
            MbEnv_ e;
            LnvNode b = {0u};
            LnvResult r;
            mb_init_(&e, 0.0f);
            lnv_node_destroy(e.ui, e.bar);
            mb_pump_(&e);
            while (e.ui->subs.free_head_ != 0u || (e.ui->subs.slot_count_ + left) % 256u != 0u) {
                LNV_CHECK_OK(lnv_node_on(e.ui, e.btn, LNV_UI_EVENT_CLICK, 0u, mb_trap_focus_cb_, NULL, NULL));
            }
            lnv_tracking_allocator_fail_after(&e.tr, k);
            r = lnv_node_create(e.ui, LNV_WIDGET_MENU_BAR, &b);
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            if (r == LNV_OK) {
                e.bar = b;
                LNV_CHECK_OK(lnv_node_insert_before(e.ui, e.col, b, e.tf));
                mb_std_model_(&e);
                mb_set_focus_(&e, e.tf);
                mb_key_(&e, MB_F10, 0u);
                LNV_CHECK_EQ_U64(mb_focus_(&e), b.id);
            } else {
                failed++;
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                mb_key_(&e, MB_F10, 0u);   /* no handler of the lost bar is left on the window */
                mb_alt_(&e, true, LNV_SCANCODE_LALT);
            }
            mb_fini_(&e);
            if (r == LNV_OK) break;
        }
    }
    LNV_CHECK(failed >= 8u);
}

typedef struct MbRoHook_ {
    MbEnv_ *e;
    bool armed;
    bool destroy_model;
    bool fired;
} MbRoHook_;

static MbRoHook_ g_mb_ro_;

static LnvMeasureResult mb_ro_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    if (g_mb_ro_.armed) {
        g_mb_ro_.armed = false;
        g_mb_ro_.fired = true;
        if (g_mb_ro_.destroy_model) {
            LnvMenuModel *m = g_mb_ro_.e->m;
            g_mb_ro_.e->m = NULL;
            lnv_menu_model_destroy(m);
        } else {
            LnvMenuModelItem item = mb_cmd_("app.save");
            LnvMenuModelItem top = mb_sub_("&Only", &item, 1u);
            LNV_CHECK_OK(lnv_menu_model_set_items(g_mb_ro_.e->m, &top, 1u));
        }
    }
    r.size = lnv_vec2(10.0f, 10.0f);
    r.baseline = NAN;
    return r;
}

/* Changing or destroying the LnvMenuModel while the UI is read-only must defer dropdown teardown cleanly (KI-1281). */
static void test_mb_read_only_model_change(void)
{
    static LnvWidgetCallbacks cb;
    int action, destroy_bar;
    for (action = 0; action < 2; ++action) {
        for (destroy_bar = 0; destroy_bar < 2; ++destroy_bar) {
            MbEnv_ e;
            LnvWidgetClassDesc d = lnv_widget_class_desc_default();
            LnvWidgetClassId cid = 0u;
            LnvNode hook = {0u}, item = {0u};
            mb_init_(&e, 0.0f);
            mb_std_model_(&e);
            cb = lnv_widget_callbacks_init();
            cb.measure = mb_ro_measure_;
            d.name = "MbRoHook";
            d.callbacks = &cb;
            LNV_CHECK_OK(lnv_ui_register_widget(e.ui, &d, &cid));
            LNV_CHECK_OK(lnv_node_create(e.ui, cid, &hook));
            LNV_CHECK_OK(lnv_node_append(e.ui, e.col, hook));
            mb_pump_(&e);

            mb_set_focus_(&e, e.tf);
            mb_alt_letter_(&e, 'f');
            LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
            item = mb_item_(&e, 0u);
            LNV_CHECK(item.id != 0u);

            memset(&g_mb_ro_, 0, sizeof(g_mb_ro_));
            g_mb_ro_.e = &e;
            g_mb_ro_.armed = true;
            g_mb_ro_.destroy_model = (action == 1);
            lnv_node_invalidate_layout(e.ui, hook);
            mb_pump_(&e);
            LNV_CHECK(g_mb_ro_.fired);

            if (destroy_bar) {
                lnv_node_destroy(e.ui, e.bar);
                LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
                mb_key_(&e, LNV_KEY_ESCAPE, 0u);
                mb_pump_(&e);
            } else {
                /* Before the next update closes the stale dropdown, clicks and keys on it must do nothing. */
                LnvClickEventArgs ca;
                memset(&ca, 0, sizeof(ca));
                ca.button = LNV_BUTTON_LEFT;
                ca.clicks = 1u;
                (void)lnv_ui_dispatch(e.ui, item, LNV_UI_EVENT_CLICK, &ca);
                LNV_CHECK_EQ_U64(e.save.n, 0u);
                mb_pump_(&e);
                LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
                LNV_CHECK_EQ_U64(e.save.n, 0u);
                LNV_CHECK_EQ_U64(mb_button_count_(&e), action == 1 ? 0u : 1u);
            }
            mb_fini_(&e);
        }
    }
}

/* Alt+Shift+<letter> must not be hijacked as a MenuBar mnemonic when not on the bar (KI-1289). */
static void test_mb_alt_shift_not_mnemonic(void)
{
    MbEnv_ e;
    LnvCommandDesc cd = lnv_command_desc_default();
    LnvCommand fmt = {0u};
    MbCount_ hit;
    memset(&hit, 0, sizeof(hit));
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    cd.name = "edit.format";
    cd.label = "Format";
    cd.shortcut.key = (LnvKey)'f';
    cd.shortcut.mods = LNV_MOD_ALT | LNV_MOD_SHIFT;
    cd.execute = mb_run_;
    cd.user = &hit;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &fmt));
    mb_set_focus_(&e, e.tf);
    mb_key_(&e, (LnvKey)'f', LNV_MOD_ALT | LNV_MOD_SHIFT);
    LNV_CHECK_EQ_U64(hit.n, 1u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    /* Plain Alt+F still opens &File, and on the bar Shift+F still opens &File. */
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    mb_key_(&e, MB_F10, 0u);
    mb_key_(&e, (LnvKey)'f', LNV_MOD_SHIFT);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_fini_(&e);
}

/* Window blur must clear Alt state on every MenuBar in the viewport, and keymap-consumed chord strokes
 * must disarm a pending left-Alt tap (KI-1290). */
static void test_mb_alt_state_blur_and_chord(void)
{
    /* 1. RAlt held when window loses focus (while editor is focused) must not break Alt+F after refocus. */
    {
        MbEnv_ e;
        mb_init_(&e, 0.0f);
        mb_std_model_(&e);
        mb_set_focus_(&e, e.btn);
        mb_alt_(&e, true, LNV_SCANCODE_RALT);
        mb_event_(&e, LNV_EVENT_WINDOW_FOCUS_LOST);
        mb_pump_(&e);
        mb_event_(&e, LNV_EVENT_WINDOW_FOCUS_GAINED);
        mb_pump_(&e);
        mb_alt_letter_(&e, 'f');
        LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
        mb_fini_(&e);
    }

    /* 2. Two-chord command whose second stroke uses Alt (Ctrl+K, Alt+F) must not leave left_alt_armed. */
    {
        MbEnv_ e;
        LnvCommandDesc cd = lnv_command_desc_default();
        LnvCommand ch = {0u};
        MbCount_ hit;
        memset(&hit, 0, sizeof(hit));
        mb_init_(&e, 0.0f);
        mb_std_model_(&e);
        cd.name = "edit.chord_alt";
        cd.label = "Chord Alt";
        cd.shortcut.key = (LnvKey)'k';
        cd.shortcut.mods = LNV_MOD_CTRL;
        cd.shortcut_second.key = (LnvKey)'f';
        cd.shortcut_second.mods = LNV_MOD_ALT;
        cd.execute = mb_run_;
        cd.user = &hit;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &ch));
        mb_set_focus_(&e, e.btn);
        mb_key_(&e, (LnvKey)'k', LNV_MOD_CTRL);
        mb_alt_(&e, true, LNV_SCANCODE_LALT);
        mb_key_(&e, (LnvKey)'f', LNV_MOD_ALT);
        mb_alt_(&e, false, LNV_SCANCODE_LALT);
        LNV_CHECK_EQ_U64(hit.n, 1u);
        LNV_CHECK_EQ_U64(mb_focus_(&e), e.btn.id);
        LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
        mb_fini_(&e);
    }
}

/* Destroying an inner scoped command while a dropdown is open must fall back to the outer/global command (KI-1292). */
static void test_mb_destroy_scoped_command_falls_back(void)
{
    MbEnv_ e;
    LnvCommandDesc cd = lnv_command_desc_default();
    LnvCommand gcmd = {0u}, lcmd = {0u};
    MbCount_ ghit, lhit;
    LnvMenuModelItem mi, top;
    LnvNode item = {0u};
    memset(&ghit, 0, sizeof(ghit));
    memset(&lhit, 0, sizeof(lhit));
    mb_init_(&e, 0.0f);
    cd.name = "doc.save";
    cd.label = "Global Save";
    cd.execute = mb_run_;
    cd.user = &ghit;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &gcmd));
    cd.label = "Local Save";
    cd.scope = e.scope;
    cd.user = &lhit;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &lcmd));
    mi = mb_cmd_("doc.save");
    top = mb_sub_("&File", &mi, 1u);
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, &top, 1u, &e.m));
    LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, e.bar, e.m));
    mb_pump_(&e);

    mb_set_focus_(&e, e.stf);
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    item = mb_item_(&e, 0u);
    LNV_CHECK(lnv_node_get_bool(e.ui, item, LNV_PROP_ENABLED));
    LNV_CHECK(strcmp(lnv_node_get_string(e.ui, item, LNV_PROP_TEXT, NULL), "Local Save") == 0);

    lnv_ui_command_destroy(e.ui, lcmd);
    LNV_CHECK(lnv_node_get_bool(e.ui, item, LNV_PROP_ENABLED));
    LNV_CHECK(strcmp(lnv_node_get_string(e.ui, item, LNV_PROP_TEXT, NULL), "Global Save") == 0);
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(ghit.n, 1u);
    LNV_CHECK_EQ_U64(lhit.n, 0u);
    mb_fini_(&e);
}

/* KI-331: non-ASCII top-level mnemonics and dropdown explicit/duplicate/first-letter mnemonics. */
static void test_mb_mnemonics_dropdown_and_unicode(void)
{
    MbEnv_ e;
    MbCount_ c_save, c_save_as, c_settings, c_open, c_options, c_print, c_exit, c_rd, c_cyr, c_sub_png;
    LnvCommand cmd;
    LnvCommandDesc cd;
    LnvMenuModelItem sub_items[1], file_items[10], cyr_items[2], tops[2];
    LnvNode sub_node;

    memset(&c_save, 0, sizeof(c_save));
    memset(&c_save_as, 0, sizeof(c_save_as));
    memset(&c_settings, 0, sizeof(c_settings));
    memset(&c_open, 0, sizeof(c_open));
    memset(&c_options, 0, sizeof(c_options));
    memset(&c_print, 0, sizeof(c_print));
    memset(&c_exit, 0, sizeof(c_exit));
    memset(&c_rd, 0, sizeof(c_rd));
    memset(&c_cyr, 0, sizeof(c_cyr));
    memset(&c_sub_png, 0, sizeof(c_sub_png));

    mb_init_(&e, 0.0f);
    cd = lnv_command_desc_default();
    cd.execute = mb_run_;

    cd.name = "m.save"; cd.label = "&Save"; cd.user = &c_save;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.save_as"; cd.label = "&Save As"; cd.user = &c_save_as;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.settings"; cd.label = "&Settings"; cd.user = &c_settings;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    lnv_ui_command_set_enabled(e.ui, cmd, false);
    cd.name = "m.open"; cd.label = "Open"; cd.user = &c_open;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.options"; cd.label = "Options"; cd.user = &c_options;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.print"; cd.label = "Print"; cd.user = &c_print;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.exit"; cd.label = "E&xit"; cd.user = &c_exit;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.rd"; cd.label = "R&&D"; cd.user = &c_rd;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    cd.name = "m.png"; cd.label = "&PNG"; cd.user = &c_sub_png;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));
    /* Cyrillic: "&Сохранить" (U+0421 / U+0441 'с') */
    cd.name = "m.cyr"; cd.label = "&\xD0\xA1\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD0\xB8\xD1\x82\xD1\x8C"; cd.user = &c_cyr;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmd));

    sub_items[0] = mb_cmd_("m.png");
    file_items[0] = mb_cmd_("m.save");
    file_items[1] = mb_cmd_("m.save_as");
    file_items[2] = mb_cmd_("m.settings");
    file_items[3] = mb_cmd_("m.open");
    file_items[4] = mb_cmd_("m.options");
    file_items[5] = mb_cmd_("m.print");
    file_items[6] = mb_cmd_("m.exit");
    file_items[7] = mb_cmd_("m.rd");
    file_items[8] = mb_sub_("&Export", sub_items, 1u);
    file_items[9] = mb_cmd_("m.cyr");

    cyr_items[0] = mb_cmd_("m.cyr");
    cyr_items[1] = mb_cmd_("m.open");

    tops[0] = mb_sub_("&File", file_items, 10u);
    /* Top-level Cyrillic mnemonic: "&Файл" (U+0424 'Ф' / U+0444 'ф') */
    tops[1] = mb_sub_("&\xD0\xA4\xD0\xB0\xD0\xB9\xD0\xBB", cyr_items, 2u);
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, tops, 2u, &e.m));
    LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, e.bar, e.m));
    mb_pump_(&e);
    mb_set_focus_(&e, e.tf);

    /* 1. Top-level non-ASCII mnemonic: Alt+Ф (uppercase U+0424) and Alt+ф (lowercase U+0444). */
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_key_(&e, (LnvKey)0x0424u, LNV_MOD_ALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK(mb_is_open_(&e, 1u));
    /* Inside Cyrillic dropdown: unique explicit mnemonic 'с' (U+0441) executes &Сохранить. */
    mb_key_(&e, (LnvKey)0x0441u, 0u);
    LNV_CHECK_EQ_U64(c_cyr.n, 1u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);

    /* Lowercase Alt+ф also opens top menu 1. */
    mb_alt_(&e, true, LNV_SCANCODE_LALT);
    mb_key_(&e, (LnvKey)0x0444u, LNV_MOD_ALT);
    mb_alt_(&e, false, LNV_SCANCODE_LALT);
    LNV_CHECK(mb_is_open_(&e, 1u));
    mb_key_(&e, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    /* 2. Unique explicit mnemonic executes immediately (E&xit -> 'x'), and semantic name strips '&' / '&&'. */
    mb_alt_letter_(&e, 'f');
    LNV_CHECK(mb_is_open_(&e, 0u));
    LNV_CHECK(mb_item_is_(&e, 0u, "Save"));
    LNV_CHECK(mb_item_is_(&e, 6u, "Exit"));
    LNV_CHECK(mb_item_is_(&e, 7u, "R&D"));
    mb_key_(&e, (LnvKey)'x', 0u);
    LNV_CHECK_EQ_U64(c_exit.n, 1u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    /* 3. Duplicate explicit mnemonics (&Save, &Save As; &Settings disabled) cycle focus without executing. */
    mb_alt_letter_(&e, 'f');
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 0u).id); /* starts on &Save */
    mb_key_(&e, (LnvKey)'s', 0u);
    LNV_CHECK_EQ_U64(c_save.n, 0u);
    LNV_CHECK_EQ_U64(c_save_as.n, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 1u).id); /* moved to &Save As */
    mb_key_(&e, (LnvKey)'s', 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 0u).id); /* wraps to &Save (skips disabled &Settings) */
    mb_key_(&e, (LnvKey)'s', 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 1u).id);
    mb_key_(&e, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_U64(c_save_as.n, 1u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    /* 4. Items without explicit mnemonic match by first letter (focus only, never auto-execute). */
    mb_alt_letter_(&e, 'f');
    mb_key_(&e, (LnvKey)'o', 0u);
    LNV_CHECK_EQ_U64(c_open.n, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 3u).id); /* Open */
    mb_key_(&e, (LnvKey)'o', 0u);
    LNV_CHECK_EQ_U64(c_options.n, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 4u).id); /* Options */
    /* Unique first-letter match ("Print") still only moves focus, does not auto-execute. */
    mb_key_(&e, (LnvKey)'p', 0u);
    LNV_CHECK_EQ_U64(c_print.n, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 5u).id);
    /* Escaped "R&&D" has no explicit mnemonic ('d' does not match it; first letter 'r' focuses it). */
    mb_key_(&e, (LnvKey)'d', 0u);
    LNV_CHECK_EQ_U64(c_rd.n, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 5u).id);
    mb_key_(&e, (LnvKey)'r', 0u);
    LNV_CHECK_EQ_U64(c_rd.n, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), mb_item_(&e, 7u).id);

    /* 5. Unique explicit mnemonic on a submenu item (&Export -> 'e') opens submenu, then 'p' runs &PNG. */
    mb_key_(&e, (LnvKey)'e', 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 2u);
    sub_node = mb_item_(&e, 0u);
    LNV_CHECK(sub_node.id != 0u);
    LNV_CHECK(mb_item_is_(&e, 0u, "PNG"));
    mb_key_(&e, (LnvKey)'p', 0u);
    LNV_CHECK_EQ_U64(c_sub_png.n, 1u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    mb_fini_(&e);
}

/* KI-375 #2: when MenuBar is narrower than the ">>" button (28 DIP), do not expose it to a11y or open via F10/Down. */
static void test_mb_narrow_bar_no_more_button(void)
{
    MbEnv_ e;
    LnvSemanticId kids[8];
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);

    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.bar, LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(e.bar), kids, 8u), 0u);

    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);

    /* Widening to 30 DIP (>= 28 DIP) restores the overflow button and keyboard access. */
    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.bar, LNV_PROP_WIDTH, lnv_length_dp(30.0f)));
    mb_pump_(&e);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(e.bar), kids, 8u), 1u);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    mb_key_(&e, MB_F10, 0u);
    mb_fini_(&e);
}

typedef struct MbLeaveOnFocusCtx_ {
    LnvNode target;
    bool armed;
    bool fired;
} MbLeaveOnFocusCtx_;

static void mb_leave_on_focus_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    MbLeaveOnFocusCtx_ *c = (MbLeaveOnFocusCtx_ *)user;
    LNV_UNUSED(ev);
    if (c->armed) {
        c->armed = false;
        c->fired = true;
        (void)lnv_node_focus(ui, c->target, LNV_FOCUS_PROGRAM);
    }
}

/* KI-375 #3e: if a focus callback leaves menu mode while lnv_wmb_open_ switches dropdowns, abort opening. */
static void test_mb_open_aborted_when_focus_cb_leaves_mode(void)
{
    MbEnv_ e;
    MbLeaveOnFocusCtx_ ctx;
    memset(&ctx, 0, sizeof(ctx));
    mb_init_(&e, 0.0f);
    mb_std_model_(&e);
    ctx.target = e.tf;
    LNV_CHECK_OK(lnv_node_on(e.ui, e.bar, LNV_UI_EVENT_FOCUS_GAINED, 0u, mb_leave_on_focus_cb_, &ctx, NULL));

    mb_set_focus_(&e, e.tf);
    mb_key_(&e, MB_F10, 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.bar.id);
    mb_key_(&e, LNV_KEY_DOWN, 0u);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 1u);
    LNV_CHECK(mb_is_open_(&e, 0u));

    /* Switching dropdown via Right closes dropdown 0 -> restores focus to bar -> callback moves focus to tf,
       leaving menu mode; lnv_wmb_open_ MUST see !st->active and NOT open dropdown 1. */
    ctx.armed = true;
    mb_key_(&e, LNV_KEY_RIGHT, 0u);
    LNV_CHECK(ctx.fired);
    LNV_CHECK_EQ_U64(mb_popups_(&e), 0u);
    LNV_CHECK_EQ_U64(mb_focus_(&e), e.tf.id);
    mb_fini_(&e);
}

LNV_TEST_SUITE(ui_menu_bar) = {
    {"ui.workbench.menubar.mouse", test_mb_mouse},
    {"ui.workbench.menubar.offset", test_mb_offset},
    {"ui.workbench.menubar.rtl", test_mb_rtl},
    {"ui.workbench.menubar.submenu", test_mb_submenu},
    {"ui.workbench.menubar.keys_in_dropdown", test_mb_keys_in_dropdown},
    {"ui.workbench.menubar.menu_mode", test_mb_menu_mode},
    {"ui.workbench.menubar.tool_bar_press", test_mb_tool_bar_press},
    {"ui.workbench.menubar.alt_tap", test_mb_alt_tap},
    {"ui.workbench.menubar.escape", test_mb_escape},
    {"ui.workbench.menubar.outside", test_mb_outside},
    {"ui.workbench.menubar.unavailable", test_mb_unavailable},
    {"ui.workbench.menubar.items_follow_commands", test_mb_items_follow_commands},
    {"ui.workbench.menubar.no_growth", test_mb_no_growth},
    {"ui.workbench.menubar.separators_and_platforms", test_mb_separators_and_platforms},
    {"ui.workbench.menubar.role_labels", test_mb_role_labels},
    {"ui.workbench.menubar.edit_roles", test_mb_edit_roles},
    {"ui.workbench.menubar.own_widgets", test_mb_own_widgets},
    {"ui.workbench.menubar.own_widgets_native", test_mb_own_widgets_native},
    {"ui.workbench.menubar.overflow", test_mb_overflow},
    {"ui.workbench.menubar.long_dropdown", test_mb_long_dropdown},
    {"ui.workbench.menubar.model_switch", test_mb_model_switch},
    {"ui.workbench.menubar.model_limits", test_mb_model_limits},
    {"ui.workbench.menubar.reentrancy", test_mb_reentrancy},
    {"ui.workbench.menubar.click_while_model_changes", test_mb_click_while_model_changes},
    {"ui.workbench.menubar.command_destroys", test_mb_command_destroys},
    {"ui.workbench.menubar.two_bars", test_mb_two_bars},
    {"ui.workbench.menubar.oom_open", test_mb_oom_open},
    {"ui.workbench.menubar.oom_create", test_mb_oom_create},
    {"ui.workbench.menubar.read_only_model_change", test_mb_read_only_model_change},
    {"ui.workbench.menubar.alt_shift_not_mnemonic", test_mb_alt_shift_not_mnemonic},
    {"ui.workbench.menubar.alt_state_blur_and_chord", test_mb_alt_state_blur_and_chord},
    {"ui.workbench.menubar.destroy_scoped_command_falls_back", test_mb_destroy_scoped_command_falls_back},
    {"ui.workbench.menubar.mnemonics_dropdown_and_unicode", test_mb_mnemonics_dropdown_and_unicode},
    {"ui.workbench.menubar.narrow_bar_no_more_button", test_mb_narrow_bar_no_more_button},
    {"ui.workbench.menubar.open_aborted_when_focus_cb_leaves_mode", test_mb_open_aborted_when_focus_cb_leaves_mode},
};
LNV_TEST_SUITE_COUNT(ui_menu_bar);
