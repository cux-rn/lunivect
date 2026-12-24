/*
 * Lunivect UI tests - functions that change the UI do not during layout and draw, nor in functions that only format or
 * count something (KI-2017).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"

#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"

#include <string.h>

/* ==== One of everything ======================================================================= */

typedef struct RoUi_ {
    LnvLogSink sink;
    LnvContext *ctx;
    LnvTheme *theme;
    LnvUi *ui;
    LnvCommand cmd, spare_cmd;
    uint64_t toast_id;
    int errors;
    LnvNode out;
    /* in the tree */
    LnvNode box, text, button, scroll, inner, list, area, combo, toast, spin, rich, tree, table, grid, dock, bar, tools, status,
        palette, canvas, video;
    /* not in the tree */
    LnvNode spare, panel, menu, dialog, popup;
} RoUi_;

static void ro_count_(void *user, const LnvLogRecord *rec)
{
    if (rec->level == LNV_LOG_ERROR) ++((RoUi_ *)user)->errors;
}

static uint32_t ro_rows_(const LnvListModel *model)
{
    LNV_UNUSED(model);
    return 3u;
}

static LnvResult ro_sub_(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void ro_unsub_(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static uint32_t ro_children_(const LnvTreeModel *model, uint64_t parent_id)
{
    LNV_UNUSED(model);
    return parent_id < 2u ? 2u : 0u;
}

static uint64_t ro_child_(const LnvTreeModel *model, uint64_t parent_id, uint32_t index)
{
    LNV_UNUSED(model);
    return parent_id * 2u + index + 1u;
}

static bool ro_has_children_(const LnvTreeModel *model, uint64_t node_id)
{
    LNV_UNUSED(model);
    return node_id < 2u;
}

static const LnvListModelVtbl k_ro_list_vtbl = {(uint32_t)sizeof(LnvListModelVtbl), ro_rows_, NULL, NULL, NULL, ro_sub_, ro_unsub_};
static const LnvTreeModelVtbl k_ro_tree_vtbl = {(uint32_t)sizeof(LnvTreeModelVtbl), ro_children_, ro_child_, ro_has_children_,
                                                NULL, NULL, NULL};
static LnvListModel ro_list_ = {&k_ro_list_vtbl};
static LnvTreeModel ro_tree_ = {&k_ro_tree_vtbl};

static uint32_t ro_props_(const LnvPropertySource *src)
{
    LNV_UNUSED(src);
    return 1u;
}

static LnvResult ro_describe_(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out)
{
    LNV_UNUSED(src);
    LNV_UNUSED(index);
    out->id = 5u;
    out->group_utf8 = "group";
    out->name_utf8 = "name";
    out->type = LNV_VALUE_FLOAT;
    return LNV_OK;
}

static LnvResult ro_get_(const LnvPropertySource *src, uint32_t id, LnvValue *out)
{
    LNV_UNUSED(src);
    LNV_UNUSED(id);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_FLOAT;
    return LNV_OK;
}

static LnvResult ro_set_(LnvPropertySource *src, uint32_t id, const LnvValue *value)
{
    LNV_UNUSED(src);
    LNV_UNUSED(id);
    LNV_UNUSED(value);
    return LNV_OK;
}

static const LnvPropertySourceVtbl k_ro_source_vtbl = {(uint32_t)sizeof(LnvPropertySourceVtbl), ro_props_, ro_describe_, ro_get_,
                                                       ro_set_};
static LnvPropertySource ro_source_ = {&k_ro_source_vtbl};

static LnvResult ro_format_(void *user, const LnvListModel *model, uint32_t index, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    LNV_UNUSED(out);
    return LNV_OK;
}

static LnvResult ro_create_row_(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    LNV_UNUSED(type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_PANEL, out);
}

static void ro_bind_row_(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t index, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
}

static void ro_execute_(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    LNV_UNUSED(user);
}

static void ro_link_(void *user, LnvUi *ui, LnvNode node, uint64_t link_id)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(link_id);
    LNV_UNUSED(user);
}

static bool ro_frame_(RoUi_ *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 800.0f;
    fi.height = 4000.0f;
    fi.time_ns = ms * LNV_NS_PER_MS;
    return lnv_ui_begin_frame(f->ui, &fi) == LNV_OK && lnv_ui_update(f->ui) == LNV_OK;
}

static LnvResult ro_columns_(RoUi_ *f)
{
    LnvTableColumnDesc c[2];
    c[0] = lnv_table_column_desc_default();
    c[0].column_id = 1u;
    c[0].sortable = true;
    c[1] = lnv_table_column_desc_default();
    c[1].column_id = 2u;
    return lnv_table_view_set_columns(f->ui, f->table, c, 2u);
}

static LnvResult ro_add_panel_(RoUi_ *f, const char *id, LnvNode content, const char *anchor)
{
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    d.panel_id = id;
    d.content = content;
    return lnv_dock_space_add_panel(f->ui, f->dock, &d, anchor, LNV_DOCK_DROP_CENTER, 0.5f);
}

static LnvResult ro_push_toast_(RoUi_ *f, uint64_t *out_id)
{
    LnvToastDesc d = lnv_toast_desc_default();
    d.message_utf8 = "toast";
    return lnv_toast_host_push(f->ui, f->toast, &d, out_id);
}

static LnvResult ro_sections_(RoUi_ *f)
{
    LnvStatusSectionDesc d;
    memset(&d, 0, sizeof(d));
    d.section_id = "s";
    d.kind = LNV_STATUS_SECTION_PROGRESS;
    d.visible = true;
    return lnv_status_bar_set_sections(f->ui, f->status, &d, 1u);
}

static LnvResult ro_tools_(RoUi_ *f)
{
    LnvToolBarItemDesc d;
    memset(&d, 0, sizeof(d));
    d.command_name = "a.b";
    return lnv_tool_bar_set_items(f->ui, f->tools, &d, 1u);
}

static bool ro_open_(RoUi_ *f)
{
    static const char *const k_items[2] = {"one", "two"};
    LnvContextDesc cd = lnv_context_desc_default();
    LnvCommandDesc cmd = lnv_command_desc_default();
    LnvNode p1 = {0u}, p2 = {0u};
    struct {
        LnvNode *node;
        LnvWidgetClassId cls;
        LnvNode *parent;
    } nodes[] = {
        {&f->box, LNV_WIDGET_COLUMN, NULL},          {&f->text, LNV_WIDGET_TEXT, &f->box},
        {&f->button, LNV_WIDGET_BUTTON, &f->box},    {&f->scroll, LNV_WIDGET_SCROLL_VIEW, &f->box},
        {&f->inner, LNV_WIDGET_PANEL, &f->scroll},   {&f->list, LNV_WIDGET_LIST_VIEW, &f->box},
        {&f->area, LNV_WIDGET_TEXT_AREA, &f->box},   {&f->combo, LNV_WIDGET_COMBO_BOX, &f->box},
        {&f->toast, LNV_WIDGET_TOAST, &f->box},      {&f->spin, LNV_WIDGET_SPIN_BOX, &f->box},
        {&f->rich, LNV_WIDGET_RICH_TEXT, &f->box},   {&f->tree, LNV_WIDGET_TREE_VIEW, &f->box},
        {&f->table, LNV_WIDGET_TABLE_VIEW, &f->box}, {&f->grid, LNV_WIDGET_PROPERTY_GRID, &f->box},
        {&f->dock, LNV_WIDGET_DOCK_SPACE, &f->box},  {&f->bar, LNV_WIDGET_MENU_BAR, &f->box},
        {&f->tools, LNV_WIDGET_TOOL_BAR, &f->box},   {&f->status, LNV_WIDGET_STATUS_BAR, &f->box},
        {&f->canvas, LNV_WIDGET_CANVAS, &f->box},    {&f->video, LNV_WIDGET_VIDEO_VIEW, &f->box},
        {&f->palette, LNV_WIDGET_COMMAND_PALETTE, NULL}, {&f->spare, LNV_WIDGET_PANEL, NULL},
        {&f->panel, LNV_WIDGET_PANEL, NULL},         {&f->menu, LNV_WIDGET_MENU, NULL},
        {&f->dialog, LNV_WIDGET_DIALOG, NULL},       {&f->popup, LNV_WIDGET_PANEL, NULL},
        {&p1, LNV_WIDGET_PANEL, NULL},               {&p2, LNV_WIDGET_PANEL, NULL},
    };
    size_t i;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    memset(f, 0, sizeof(*f));
    f->sink = lnv_log_sink_init();
    f->sink.write = ro_count_;
    f->sink.user = f;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    if (lnv_theme_create_builtin(f->ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &f->theme) != LNV_OK) return false;
    if (lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) !=
        LNV_OK) {
        return false;
    }
    (void)lnv_ui_register_widget_menu_bar(f->ui);
    (void)lnv_ui_register_widget_command_palette(f->ui);
    for (i = 0u; i < sizeof(nodes) / sizeof(nodes[0]); ++i) {
        if (lnv_node_create(f->ui, nodes[i].cls, nodes[i].node) != LNV_OK) return false;
        if (nodes[i].parent != NULL && lnv_node_append(f->ui, *nodes[i].parent, *nodes[i].node) != LNV_OK) return false;
    }
    if (lnv_node_append(f->ui, lnv_ui_root(f->ui), f->box) != LNV_OK) return false;
    cmd.name = "a.b";
    cmd.label = "b";
    cmd.execute = ro_execute_;
    cmd.checkable = true;
    if (lnv_ui_command_create(f->ui, &cmd, &f->cmd) != LNV_OK) return false;
    cmd.name = "a.c";
    if (lnv_ui_command_create(f->ui, &cmd, &f->spare_cmd) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->scroll, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->inner, LNV_PROP_HEIGHT, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f->ui, f->list, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_text_area_set_text(f->ui, f->area, "some text", 9u));
    LNV_CHECK_OK(lnv_combo_box_set_items(f->ui, f->combo, k_items, 2u));
    LNV_CHECK_OK(ro_push_toast_(f, &f->toast_id));
    LNV_CHECK_OK(lnv_tree_view_set_model(f->ui, f->tree, &ro_tree_));
    LNV_CHECK_OK(ro_columns_(f));
    LNV_CHECK_OK(lnv_table_view_set_model(f->ui, f->table, &ro_list_));
    LNV_CHECK_OK(lnv_property_grid_set_source(f->ui, f->grid, &ro_source_));
    LNV_CHECK_OK(ro_add_panel_(f, "p1", p1, NULL));
    LNV_CHECK_OK(ro_add_panel_(f, "p2", p2, "p1"));
    LNV_CHECK_OK(ro_sections_(f));
    LNV_CHECK_OK(ro_tools_(f));
    del.create_item = ro_create_row_;
    del.bind_item = ro_bind_row_;
    LNV_CHECK_OK(lnv_list_view_set_delegate(f->ui, f->list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(f->ui, f->list, &ro_list_));
    LNV_CHECK_OK(lnv_node_capture_pointer(f->ui, f->button, 7u));
    return ro_frame_(f, 16);
}

static void ro_close_(RoUi_ *f)
{
    lnv_ui_destroy(f->ui);
    lnv_theme_release(f->theme);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
}

/* ==== The functions =========================================================================== */

/* Functions without a result: LNV_OK if they did something. */
static LnvResult ro_did_(bool did) { return did ? LNV_OK : LNV_ERR_PRECONDITION; }

static bool ro_captured_(const RoUi_ *f)
{
    size_t i;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        if (f->ui->pointers[i].active && f->ui->pointers[i].capture_node.id != 0u) return true;
    }
    return false;
}

static LnvResult ro_release_pointer_(RoUi_ *f)
{
    lnv_ui_release_pointer(f->ui, 7u);
    return ro_did_(!ro_captured_(f));
}

static LnvResult ro_command_set_enabled_(RoUi_ *f)
{
    lnv_ui_command_set_enabled(f->ui, f->cmd, false);
    return ro_did_(!lnv_ui_command_is_enabled(f->ui, f->cmd));
}

static LnvResult ro_command_destroy_(RoUi_ *f)
{
    const LnvNode everywhere = {0u};
    LnvCommand c = {0u};
    lnv_ui_command_destroy(f->ui, f->spare_cmd);
    return ro_did_(lnv_ui_find_command(f->ui, "a.c", everywhere, &c) != LNV_OK);
}

static LnvResult ro_node_destroy_(RoUi_ *f)
{
    lnv_node_destroy(f->ui, f->spare);
    return ro_did_(!lnv_node_is_valid(f->ui, f->spare));
}

static LnvResult ro_close_popup_(RoUi_ *f)
{
    lnv_ui_close_popup(f->ui, f->popup);
    return ro_did_(!lnv_uipop_is_open_(f->ui, f->popup));
}

static LnvResult ro_menu_close_(RoUi_ *f)
{
    lnv_menu_close(f->ui, f->menu);
    return ro_did_(!lnv_uipop_is_open_(f->ui, f->menu));
}

static LnvResult ro_dialog_close_(RoUi_ *f)
{
    lnv_dialog_close(f->ui, f->dialog, 0);
    return ro_did_(!lnv_uipop_is_open_(f->ui, f->dialog));
}

static LnvResult ro_begin_frame_(RoUi_ *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 700.0f;
    fi.height = 700.0f;
    fi.time_ns = 64 * LNV_NS_PER_MS;
    return lnv_ui_begin_frame(f->ui, &fi);
}

static LnvResult ro_insets_(RoUi_ *f)
{
    LnvUiSafeInsets s = lnv_ui_safe_insets_default();
    s.safe = lnv_thickness(1.0f, 2.0f, 3.0f, 4.0f);
    return lnv_ui_set_safe_insets(f->ui, &s);
}

static LnvResult ro_strings_(RoUi_ *f)
{
    LnvUiStringEntry e;
    e.id = LNV_UI_STR_COPY;
    e.utf8 = "copy that";
    return lnv_ui_set_string_overrides(f->ui, &e, 1u);
}

static LnvResult ro_command_create_(RoUi_ *f)
{
    LnvCommandDesc d = lnv_command_desc_default();
    LnvCommand c;
    d.name = "a.d";
    d.execute = ro_execute_;
    return lnv_ui_command_create(f->ui, &d, &c);
}

static LnvResult ro_animate_(RoUi_ *f)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 0.5f;
    return lnv_node_animate_to(f->ui, f->button, LNV_PROP_OPACITY, &v, LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL);
}

static LnvResult ro_open_popup_(RoUi_ *f)
{
    LnvPopupDesc d = lnv_popup_desc_default();
    d.content = f->popup;
    return lnv_ui_open_popup(f->ui, &d);
}

static LnvResult ro_list_delegate_(RoUi_ *f)
{
    LnvListViewDelegate d = lnv_list_view_delegate_default();
    d.create_item = ro_create_row_;
    d.bind_item = ro_bind_row_;
    return lnv_list_view_set_delegate(f->ui, f->list, &d);
}

static LnvResult ro_select_(RoUi_ *f)
{
    const uint32_t one = 1u;
    return lnv_list_view_set_selection(f->ui, f->list, &one, 1u);
}

static LnvTextRange ro_range_(uint32_t a, uint32_t b)
{
    LnvTextRange r;
    r.start_byte = a;
    r.end_byte = b;
    return r;
}

static LnvResult ro_combo_items_(RoUi_ *f)
{
    static const char *const k_items[1] = {"three"};
    return lnv_combo_box_set_items(f->ui, f->combo, k_items, 1u);
}

static LnvResult ro_spans_(RoUi_ *f)
{
    LnvRichTextSpan s;
    memset(&s, 0, sizeof(s));
    s.text_utf8 = "rich";
    s.text_len = 4u;
    s.font_scale = 1.0f;
    return lnv_rich_text_set_spans(f->ui, f->rich, &s, 1u);
}

static LnvResult ro_column_states_(RoUi_ *f)
{
    LnvTableColumnState s = lnv_table_column_state_default();
    s.column_id = 1u;
    s.width_dip = 60.0f;
    return lnv_table_view_set_column_states(f->ui, f->table, &s, 1u);
}

static LnvResult ro_tree_delegate_(RoUi_ *f)
{
    LnvTreeViewDelegate d = lnv_tree_view_delegate_default();
    d.create_item = ro_create_row_;
    return lnv_tree_view_set_delegate(f->ui, f->tree, &d);
}

static LnvResult ro_cell_delegate_(RoUi_ *f)
{
    LnvTableCellDelegate d = lnv_table_cell_delegate_default();
    d.create_cell = ro_create_row_;
    return lnv_table_view_set_delegate(f->ui, f->table, &d);
}

static LnvResult ro_commit_sort_(RoUi_ *f)
{
    bool done = false;
    return lnv_table_view_commit_sort(f->ui, f->table, 1u, 1u, LNV_SORT_ASC, &done);
}

static LnvResult ro_grid_value_(RoUi_ *f)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 0.5f;
    return lnv_property_grid_set_value(f->ui, f->grid, 5u, &v);
}

static LnvResult ro_keys_(RoUi_ *f)
{
    LnvKeyChord c;
    memset(&c, 0, sizeof(c));
    c.first.key = LNV_KEY_F1;
    c.first.mods = LNV_MOD_CTRL;
    return lnv_ui_keymap_set_user(f->ui, "a.b", &c, 1u);
}

#define RO_CALLS(X)                                                                                            \
    X(set_fonts, lnv_ui_set_fonts(f->ui, NULL))                                                                \
    X(begin_frame, ro_begin_frame_(f))                                                                         \
    X(update, lnv_ui_update(f->ui))                                                                            \
    X(node_create, lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->out))                                          \
    X(node_create_by_name, lnv_node_create_by_name(f->ui, "Panel", &f->out))                                   \
    X(node_destroy, ro_node_destroy_(f))                                                                       \
    X(node_append, lnv_node_append(f->ui, f->box, f->panel))                                                   \
    X(node_insert_before, lnv_node_insert_before(f->ui, f->box, f->panel, f->button))                          \
    X(node_detach, lnv_node_detach(f->ui, f->text))                                                            \
    X(node_set_name, lnv_node_set_name(f->ui, f->button, "name"))                                              \
    X(canvas_set_draw, lnv_ui_canvas_set_draw(f->ui, f->canvas, NULL, NULL))                                   \
    X(scroll_to, lnv_scroll_view_scroll_to(f->ui, f->scroll, lnv_vec2(0.0f, 10.0f), false))                    \
    X(scroll_into_view, lnv_node_scroll_into_view(f->ui, f->button, false))                                    \
    X(node_set, lnv_node_set_float(f->ui, f->button, LNV_PROP_OPACITY, 0.5f))                                  \
    X(node_set_string, lnv_node_set_string(f->ui, f->text, LNV_PROP_TEXT, "t"))                                \
    X(node_clear, lnv_node_clear(f->ui, f->button, LNV_PROP_OPACITY))                                          \
    X(node_animate_to, ro_animate_(f))                                                                         \
    X(node_set_state, lnv_node_set_state(f->ui, f->button, LNV_STATE_CHECKED, true))                           \
    X(node_add_class, lnv_node_add_class(f->ui, f->button, "x"))                                               \
    X(node_remove_class, lnv_node_remove_class(f->ui, f->button, "x"))                                         \
    X(set_theme, lnv_ui_set_theme(f->ui, f->theme))                                                            \
    X(node_set_theme, lnv_node_set_theme(f->ui, f->box, f->theme))                                             \
    X(set_reduced_transparency, lnv_ui_set_reduced_transparency(f->ui, true))                                  \
    X(dispatch, lnv_ui_dispatch(f->ui, f->button, LNV_UI_EVENT_CLICK, NULL))                                   \
    X(capture_pointer, lnv_node_capture_pointer(f->ui, f->button, 8u))                                         \
    X(release_pointer, ro_release_pointer_(f))                                                                 \
    X(node_focus, lnv_node_focus(f->ui, f->button, LNV_FOCUS_PROGRAM))                                         \
    X(move_focus, ro_did_(lnv_ui_move_focus(f->ui, LNV_FOCUS_NEXT)))                                           \
    X(command_create, ro_command_create_(f))                                                                   \
    X(command_destroy, ro_command_destroy_(f))                                                                 \
    X(command_set_enabled, ro_command_set_enabled_(f))                                                         \
    X(command_execute, lnv_ui_command_execute(f->ui, f->cmd))                                                  \
    X(command_set_checked, lnv_ui_command_set_checked(f->ui, f->cmd, true))                                    \
    X(command_set_label, lnv_ui_command_set_label(f->ui, f->cmd, "label"))                                     \
    X(command_set_icon, lnv_ui_command_set_icon(f->ui, f->cmd, NULL))                                          \
    X(open_popup, ro_open_popup_(f))                                                                           \
    X(close_popup, ro_close_popup_(f))                                                                         \
    X(menu_open, lnv_menu_open(f->ui, f->menu, f->button, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)))              \
    X(menu_open_context, lnv_menu_open_context(f->ui, f->menu, f->button, lnv_vec2(1.0f, 1.0f)))               \
    X(menu_close, ro_menu_close_(f))                                                                           \
    X(dialog_open, lnv_dialog_open(f->ui, f->dialog, f->button))                                               \
    X(dialog_close, ro_dialog_close_(f))                                                                       \
    X(set_string_overrides, ro_strings_(f))                                                                    \
    X(set_safe_insets, ro_insets_(f))                                                                          \
    X(set_safe_area_mode, lnv_ui_set_safe_area_mode(f->ui, LNV_SAFE_AREA_MANUAL))                              \
    X(list_set_model, lnv_list_view_set_model(f->ui, f->list, NULL))                                           \
    X(list_set_delegate, ro_list_delegate_(f))                                                                 \
    X(list_scroll_to, lnv_list_view_scroll_to_index(f->ui, f->list, 1u, LNV_LIST_SCROLL_START, false))         \
    X(list_set_selection, ro_select_(f))                                                                       \
    X(list_clear_selection, lnv_list_view_clear_selection(f->ui, f->list))                                     \
    X(video_set_frame, lnv_video_view_set_frame(f->ui, f->video, NULL, 0u, 0u))                                \
    X(video_set_subtitle, lnv_video_view_set_subtitle(f->ui, f->video, NULL, 0u))                              \
    X(area_set_text, lnv_text_area_set_text(f->ui, f->area, "x", 1u))                                          \
    X(area_set_selection, lnv_text_area_set_selection(f->ui, f->area, ro_range_(1u, 2u)))                      \
    X(area_replace_range, lnv_text_area_replace_range(f->ui, f->area, ro_range_(0u, 1u), "y", 1u))             \
    X(area_scroll_to_line, lnv_text_area_scroll_to_line(f->ui, f->area, 0u))                                   \
    X(area_undo, lnv_text_area_undo(f->ui, f->area))                                                           \
    X(area_redo, lnv_text_area_redo(f->ui, f->area))                                                           \
    X(combo_set_model, lnv_combo_box_set_model(f->ui, f->combo, &ro_list_, ro_format_, NULL))                  \
    X(combo_set_items, ro_combo_items_(f))                                                                     \
    X(combo_set_open, lnv_combo_box_set_open(f->ui, f->combo, true))                                           \
    X(toast_push, ro_push_toast_(f, &f->toast_id))                                                             \
    X(toast_dismiss, lnv_toast_host_dismiss(f->ui, f->toast, f->toast_id))                                     \
    X(toast_clear, lnv_toast_host_clear(f->ui, f->toast))                                                      \
    X(spin_set_value, lnv_spin_box_set_value(f->ui, f->spin, 3.0))                                             \
    X(spin_set_range, lnv_spin_box_set_range(f->ui, f->spin, 1.0, 9.0, 1.0, 0))                                \
    X(rich_set_spans, ro_spans_(f))                                                                            \
    X(rich_set_link_callback, lnv_rich_text_set_link_callback(f->ui, f->rich, ro_link_, NULL))                 \
    X(tree_set_model, lnv_tree_view_set_model(f->ui, f->tree, NULL))                                           \
    X(tree_set_delegate, ro_tree_delegate_(f))                                                                 \
    X(tree_expand, lnv_tree_view_expand(f->ui, f->tree, 1u))                                                   \
    X(tree_collapse, lnv_tree_view_collapse(f->ui, f->tree, 1u))                                               \
    X(tree_select, lnv_tree_view_select_node(f->ui, f->tree, 2u, true))                                        \
    X(table_set_columns, ro_columns_(f))                                                                       \
    X(table_set_column_states, ro_column_states_(f))                                                           \
    X(table_set_model, lnv_table_view_set_model(f->ui, f->table, NULL))                                        \
    X(table_set_delegate, ro_cell_delegate_(f))                                                                \
    X(table_request_sort, lnv_table_view_request_sort(f->ui, f->table, 1u, LNV_SORT_ASC, NULL))                \
    X(table_commit_sort, ro_commit_sort_(f))                                                                   \
    X(table_set_selected_row, lnv_table_view_set_selected_row(f->ui, f->table, 1u, true))                      \
    X(grid_set_source, lnv_property_grid_set_source(f->ui, f->grid, NULL))                                     \
    X(grid_refresh, lnv_property_grid_refresh(f->ui, f->grid))                                                 \
    X(grid_toggle_group, lnv_property_grid_toggle_group(f->ui, f->grid, "group"))                              \
    X(grid_set_value, ro_grid_value_(f))                                                                       \
    X(dock_add_panel, ro_add_panel_(f, "p3", f->panel, "p1"))                                                  \
    X(dock_remove_panel, lnv_dock_space_remove_panel(f->ui, f->dock, "p1"))                                    \
    X(dock_activate_panel, lnv_dock_space_activate_panel(f->ui, f->dock, "p1"))                                \
    X(tools_set_items, ro_tools_(f))                                                                           \
    X(status_set_sections, ro_sections_(f))                                                                    \
    X(status_set_text, lnv_status_bar_set_text(f->ui, f->status, "s", "text"))                                 \
    X(status_set_progress, lnv_status_bar_set_progress(f->ui, f->status, "s", 0.5f, false, true))              \
    X(status_set_visible, lnv_status_bar_set_visible(f->ui, f->status, "s", false))                            \
    X(menu_bar_set_model, lnv_menu_bar_set_model(f->ui, f->bar, NULL))                                         \
    X(keymap_set_user, ro_keys_(f))                                                                            \
    X(keymap_reset_user, lnv_ui_keymap_reset_user(f->ui, NULL))                                                \
    X(keymap_set_chord_timeout, lnv_ui_keymap_set_chord_timeout_ms(f->ui, 900u))                               \
    X(palette_open, lnv_command_palette_open(f->ui, f->palette, LNV_VIEWPORT_MAIN, NULL))

#define RO_FN(name, call) \
    static LnvResult ro_call_##name(RoUi_ *f) { return (call); }
RO_CALLS(RO_FN)

typedef struct RoCall_ {
    const char *name;
    LnvResult (*call)(RoUi_ *f);
} RoCall_;

#define RO_ENTRY(name, call) {#name, ro_call_##name},
static const RoCall_ k_ro_calls[] = {RO_CALLS(RO_ENTRY)};

/* Each of them does what it should, but not while the UI is laid out or drawn, or in a function that formats an item: then
 * it says so, once. */
static void test_read_only(void)
{
    static const char *const k_where[3] = {"layout", "draw", "a function that formats"};
    size_t i;
    for (i = 0u; i < sizeof(k_ro_calls) / sizeof(k_ro_calls[0]); ++i) {
        const RoCall_ *c = &k_ro_calls[i];
        const bool quiet = c->call == ro_call_move_focus || c->call == ro_call_close_popup || c->call == ro_call_menu_close ||
                           c->call == ro_call_dialog_close;
        RoUi_ f;
        LnvResult r;
        int where;
        LNV_REQUIRE(ro_open_(&f));
        if (c->call == ro_call_close_popup) LNV_CHECK_OK(ro_open_popup_(&f));
        if (c->call == ro_call_menu_close) LNV_CHECK_OK(ro_call_menu_open(&f));
        if (c->call == ro_call_dialog_close) LNV_CHECK_OK(ro_call_dialog_open(&f));
        for (where = 0; where < 3; ++where) {
            const uint32_t dirty = f.ui->tree_dirty;
            f.errors = 0;
            if (where == 0) f.ui->in_layout_depth++;
            if (where == 1) f.ui->in_draw = true;
            if (where == 2) f.ui->read_only_depth++;
            r = c->call(&f);
            if (where == 0) f.ui->in_layout_depth--;
            if (where == 1) f.ui->in_draw = false;
            if (where == 2) f.ui->read_only_depth--;
            if (r != LNV_ERR_PRECONDITION || f.errors != (quiet ? 0 : 1) || f.ui->tree_dirty != dirty) {
                lnv_test_failf(__FILE__, __LINE__, "%s during %s: %d, %d errors, dirty %x", c->name, k_where[where], (int)r, f.errors,
                               (unsigned)(f.ui->tree_dirty ^ dirty));
            }
        }
        r = c->call(&f);
        if (r != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "%s: %d", c->name, (int)r);
        LNV_CHECK(ro_frame_(&f, 128));
        ro_close_(&f);
    }
}

LNV_TEST_SUITE(ui_read_only) = {
    {"ui.read_only.setters", test_read_only},
};
LNV_TEST_SUITE_COUNT(ui_read_only);
