/*
 * The test of LogView, without a window (see ../widget-test-host).
 * SPDX-License-Identifier: MIT
 *
 *   custom-widget --res-dir <this folder>    checks; writes pictures of the widget into the current folder
 *   custom-widget --write                    writes widgets.json into the current folder: run it in this folder after each
 *                                            change of the properties or events, and restart the language server of your editor
 */
#include "../widget-test-host/host.h"
#include "log_view.h"

#include "lunivect/core/files.h"
#include "lunivect/core/fs.h"
#include "lunivect/layout.h"
#include "lunivect/ui_custom.h"

#include <math.h>
#include <string.h>

#define LINES 10000000u

static int g_failed;

static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "  ok  " : "FAILED", what);
    if (!ok) ++g_failed;
}

/* ---- the application: a log that is computed, and handlers for the events ---- */

typedef struct App {
    uint64_t reads, opened, limit;
    const char *odd; /* line 1 */
    uint32_t changes;
    bool out_of_bounds;
    LogViewRange last;
} App;

static size_t read_line(void *user, uint64_t line, char *buf, size_t cap)
{
    App *app = (App *)user;
    int n;
    if (app->limit > 0u && line >= app->limit) {
        app->out_of_bounds = true;
        return 0u;
    }
    n = snprintf(buf, cap, "%08llu  %s", (unsigned long long)line,
                 line % 7u == 3u ? "GET /caf\xC3\xA9 200" : "worker: nothing to do");
    ++app->reads;
    if (line == 1u && app->odd != NULL) {
        memcpy(buf, app->odd, strlen(app->odd));
        return strlen(app->odd);
    }
    return n > 0 && (size_t)n < cap ? (size_t)n : 0u;
}

static void on_selection(LnvUi *ui, LnvUiEvent *e, void *user)
{
    App *app = (App *)user;
    char text[64];
    app->last = *(const LogViewRange *)e->args;
    ++app->changes;
    (void)snprintf(text, sizeof(text), "%llu lines from %llu", (unsigned long long)app->last.count,
                   (unsigned long long)app->last.first);
    (void)lnv_node_set_string(ui, lnv_ui_find(ui, lnv_ui_root(ui), "status"), LNV_PROP_TEXT, text);
}

static void on_open(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    ((App *)user)->opened = *(const uint64_t *)e->args;
}

static void on_destroy(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(user);
    lnv_node_destroy(ui, e->current);
}

/* ---- widgets.json tells the tools about LogView. It has to be what the program says ---- */

static void test_widgets_json(Host *h, LnvLayoutSchema *schema, const LnvFileSystem *files, bool write)
{
    const LnvAllocator *allocator = lnv_context_allocator(lnv_ui_context(host_ui(h)));
    LnvStrBuf json;
    void *file = NULL;
    size_t size = 0u;
    lnv_strbuf_init(&json, allocator);
    host_check(h, lnv_layout_schema_write_json(schema, &json), "lnv_layout_schema_write_json");
    if (write) {
        host_check(h, lnv_fs_write_all("widgets.json", json.data, json.len, LNV_FS_REPLACE), "write widgets.json");
    } else {
        host_check(h, lnv_fs_read_all(files, "widgets.json", allocator, 1u << 20, &file, &size), "read widgets.json");
        check(size == json.len && memcmp(file, json.data, size) == 0, "widgets.json is up to date (else run with --write)");
        lnv_free(allocator, file, size + 1u, LNV_ALIGNOF(char));
    }
    lnv_strbuf_destroy(&json);
}

static LnvLayoutInstance *load_view(Host *h, LnvLayoutSchema *schema, const LnvFileSystem *files)
{
    LnvLayoutLoadDesc load = lnv_layout_load_desc_default();
    LnvLayoutInstantiateDesc desc = lnv_layout_instantiate_desc_default();
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *instance = NULL;
    load.fs = files;
    load.schema = schema; /* without it LogView is an unknown widget */
    host_check(h, lnv_layout_load_uri(lnv_ui_context(host_ui(h)), "res://view.lnvl", &load, &doc, NULL), "view.lnvl");
    host_check(h, lnv_layout_instantiate(host_ui(h), doc, &desc, &instance), "lnv_layout_instantiate");
    lnv_layout_doc_release(doc);
    return instance;
}

/* ---- helpers for looking at the widget ---- */

static LnvScrollState scroll_of(Host *h, LnvNode log)
{
    LnvScrollState s = lnv_scroll_state_init();
    host_check(h, lnv_scroll_area_state(host_ui(h), log, &s), "lnv_scroll_area_state");
    return s;
}

static bool selected(Host *h, LnvNode log, uint64_t first, uint64_t count)
{
    const LogViewRange r = log_view_selection(host_ui(h), log);
    if (r.first == first && r.count == count) return true;
    printf("       %llu lines from %llu\n", (unsigned long long)r.count, (unsigned long long)r.first);
    return false;
}

/* The line that a screen reader finds at the top of the view, and where it is. */
static uint64_t line_at(Host *h, float x, float y, LnvRect *out_place)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    host_check(h, lnv_ui_semantic_info(host_ui(h), lnv_ui_semantic_hit_test(host_ui(h), lnv_vec2(x, y)), &info), "a line");
    *out_place = info.bounds_dip;
    return info.pos_in_set - 1u;
}

static bool on_pixels(float dip, float scale) { return fabsf(dip * scale - roundf(dip * scale)) < 0.01f; }

static void press(Host *h, LnvKey key, LnvKeyMods mods)
{
    host_key(h, key, mods);
    host_frame(h, 16u);
}

static void click_twice(Host *h, float x, float y, LnvPointerButton button)
{
    LnvEvent e;
    uint32_t i;
    memset(&e, 0, sizeof(e));
    e.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    e.u.pointer.x = x;
    e.u.pointer.y = y;
    e.u.pointer.button = button;
    for (i = 0u; i < 4u; ++i) {
        e.type = i % 2u == 0u ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP;
        e.timestamp_ns = host_now(h);
        e.u.pointer.buttons = i % 2u == 0u ? LNV_BUTTON_MASK(button) : 0u;
        e.u.pointer.clicks = i / 2u + 1u;
        host_check(h, lnv_ui_push_event(host_ui(h), &e), "lnv_ui_push_event");
    }
    host_frame(h, 16u);
}

static uint32_t differ(Host *h, const HostPicture *before)
{
    HostPicture now = host_picture(h);
    const uint32_t n = host_picture_diff(before, &now, 0u, NULL);
    host_picture_free(&now);
    return n;
}

static void save(Host *h, const char *path)
{
    HostPicture p = host_picture(h);
    host_picture_save(h, &p, path);
    host_picture_free(&p);
}

int main(int argc, char **argv)
{
    static const LnvBuiltinTheme themes[3] = {LNV_BUILTIN_THEME_DARK, LNV_BUILTIN_THEME_HIGH_CONTRAST, LNV_BUILTIN_THEME_LIGHT};
    static const char *const pictures[3] = {"log_view_dark.png", "log_view_high_contrast.png", "log_view_light.png"};
    const char *folder = ".";
    Host *h = host_open(640u, 400u, 1.5f, LNV_BUILTIN_THEME_LIGHT);
    LnvUi *ui = host_ui(h);
    LnvFileSystem *files = NULL;
    LnvLayoutSchema *schema = NULL;
    LnvLayoutInstance *view;
    LogViewSource source;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId part;
    LnvScrollState before;
    HostPicture picture;
    LnvRect box;
    LnvNode log;
    App app;
    bool write = false;
    uint64_t reads;
    float row, x, y;
    int i;

    memset(&app, 0, sizeof(app));
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--write") == 0) write = true;
        if (strcmp(argv[i], "--res-dir") == 0 && i + 1 < argc) folder = argv[++i];
    }
    host_check(h, lnv_dir_file_system_create(NULL, folder, &files), folder);
    host_check(h, log_view_register(ui), "log_view_register");
    host_check(h, lnv_ui_register_handler(ui, "show_selection", on_selection, &app), "show_selection");
    host_check(h, lnv_ui_register_handler(ui, "open_line", on_open, &app), "open_line");
    host_check(h, lnv_layout_schema_create(ui, &schema), "lnv_layout_schema_create"); /* after all classes are registered */
    test_widgets_json(h, schema, files, write);
    view = load_view(h, schema, files);
    lnv_layout_schema_release(schema);
    lnv_dir_file_system_destroy(files);

    log = lnv_ui_find(ui, lnv_ui_root(ui), "log");
    source.count = LINES;
    source.read = read_line;
    source.user = &app;
    host_check(h, log_view_set_source(ui, log, &source), "log_view_set_source");
    host_frame(h, 16u);
    host_settle(h);
    box = lnv_node_window_bounds(ui, log);
    row = (float)((scroll_of(h, log).max_y + (double)scroll_of(h, log).view.h) / LINES);
    x = box.x + 60.0f;
    y = box.y + scroll_of(h, log).view.y;

    printf("== reading and drawing\n");
    check(app.reads < 50u, "of ten million lines only those in view have been read");
    reads = app.reads;
    for (i = 0; i < 100; ++i) host_frame(h, 16u);
    check(app.reads == reads, "nothing is read while nothing happens");
    check(scroll_of(h, log).pos_y == scroll_of(h, log).max_y, "a log begins at its end");
    press(h, LNV_KEY_TAB, 0u);
    press(h, LNV_KEY_HOME, 0u);
    app.changes = 0u;
    host_wheel(h, x, y, -1.0f, 0u);
    host_frame(h, 16u);
    host_settle(h);
    check(fabs(scroll_of(h, log).pos_y - 48.0) < 0.01, "the wheel scrolls");
    host_wheel(h, x, y, 1.0f, 0u);
    host_frame(h, 16u);
    host_settle(h);

    printf("== selecting\n");
    host_click(h, x, y + 2.5f * row, 0u);
    host_frame(h, 16u);
    check(selected(h, log, 2u, 1u) && app.changes == 1u && app.last.first == 2u, "a click selects a line, and the event says so");
    check(lnv_node_eq(lnv_ui_focused(ui), log), "and gives the focus");
    host_click(h, x, y + 5.5f * row, LNV_MOD_SHIFT);
    host_frame(h, 16u);
    check(selected(h, log, 2u, 4u), "Shift+click selects up to there");
    host_right_click(h, x, y + 3.5f * row, 0u);
    host_frame(h, 16u);
    check(selected(h, log, 2u, 4u), "a right click on the selection keeps it for the menu");
    press(h, (LnvKey)'c', LNV_MOD_PRIMARY);
    check(strcmp(host_clipboard(h), "00000002  worker: nothing to do\n00000003  GET /caf\xC3\xA9 200\n"
                                    "00000004  worker: nothing to do\n00000005  worker: nothing to do\n") == 0, "copying");
    host_right_click(h, x, y + 8.5f * row, 0u);
    host_frame(h, 16u);
    check(selected(h, log, 8u, 1u), "and elsewhere it selects that line first");
    host_click(h, x, y + 5.5f * row, 0u);
    press(h, LNV_KEY_DOWN, 0u);
    check(selected(h, log, 6u, 1u), "Down");
    press(h, LNV_KEY_UP, LNV_MOD_SHIFT);
    check(selected(h, log, 5u, 2u), "Shift+Up");
    i = (int)app.changes;
    press(h, LNV_KEY_END, 0u);
    check(selected(h, log, LINES - 1u, 1u) && scroll_of(h, log).pos_y == scroll_of(h, log).max_y, "End shows the last line");
    check((int)app.changes == i + 1, "one event for one change");
    press(h, LNV_KEY_END, 0u);
    check((int)app.changes == i + 1, "and none for no change");
    save(h, "log_view_end.png");
    host_click(h, x, box.y + box.h - 4.0f, 0u);
    host_frame(h, 16u);
    check(selected(h, log, LINES - 1u, 1u), "a click at the end of ten million lines hits the right one");
    press(h, LNV_KEY_PAGEUP, 0u);
    check(log_view_selection(ui, log).first < LINES - 10u, "Page Up");
    press(h, LNV_KEY_RETURN, 0u);
    check(app.opened == log_view_selection(ui, log).first, "Enter opens the line");
    app.opened = 0u;
    click_twice(h, x, y + 4.5f * row, LNV_BUTTON_RIGHT);
    check(app.opened == 0u && log_view_selection(ui, log).count == 1u, "a double click with the right button only selects");
    click_twice(h, x, y + 4.5f * row, LNV_BUTTON_LEFT);
    check(app.opened > 0u && app.opened == log_view_selection(ui, log).first, "with the left one it opens the line");
    press(h, (LnvKey)'a', LNV_MOD_PRIMARY);
    check(selected(h, log, 0u, LINES), "everything");
    press(h, (LnvKey)'c', LNV_MOD_PRIMARY);
    reads = strlen(host_clipboard(h));
    check(reads <= LOG_VIEW_MAX_COPY && reads > LOG_VIEW_MAX_COPY - 1024u, "copying has a limit");
    press(h, LNV_KEY_HOME, 0u);
    check(selected(h, log, 0u, 1u) && scroll_of(h, log).pos_y == 0.0, "Home");

    printf("== dragging\n");
    host_mouse_move(h, x, y + 1.5f * row);
    host_mouse_down(h, x, y + 1.5f * row, 1u, 0u);
    host_mouse_move(h, x, y + 3.5f * row);
    host_frame(h, 16u);
    check(selected(h, log, 1u, 3u), "dragging selects");
    host_mouse_move(h, x, box.y + box.h + 30.0f);
    for (i = 0; i < 60; ++i) host_frame(h, 16u);
    check(scroll_of(h, log).pos_y > 200.0 && log_view_selection(ui, log).count > 20u, "below the edge it scrolls and selects on");
    host_mouse_up(h, x, box.y + box.h + 30.0f);
    host_frame(h, 16u);
    host_settle(h);

    printf("== fingers\n");
    before = scroll_of(h, log);
    app.last = log_view_selection(ui, log);
    host_touch_down(h, 0u, x, y + 150.0f);
    for (i = 1; i <= 10; ++i) {
        host_touch_move(h, 0u, x, y + 150.0f - 10.0f * (float)i);
        host_frame(h, 16u);
    }
    host_touch_up(h, 0u, x, y + 50.0f);
    host_frame(h, 16u);
    host_settle(h);
    check(scroll_of(h, log).pos_y > before.pos_y + 90.0 && selected(h, log, app.last.first, app.last.count),
          "a finger scrolls and selects nothing");
    host_touch_down(h, 0u, x, y + 50.0f);
    host_frame(h, 16u);
    host_touch_up(h, 0u, x, y + 50.0f);
    host_frame(h, 16u);
    check(log_view_selection(ui, log).count == 1u, "a tap selects");

    printf("== new lines\n");
    press(h, LNV_KEY_END, 0u);
    host_check(h, log_view_set_count(ui, log, LINES + 500u), "log_view_set_count");
    host_frame(h, 16u);
    check(scroll_of(h, log).pos_y == scroll_of(h, log).max_y, "at the end the view goes along");
    press(h, LNV_KEY_HOME, 0u);
    host_check(h, log_view_set_count(ui, log, LINES + 1000u), "log_view_set_count");
    host_frame(h, 16u);
    check(scroll_of(h, log).pos_y == 0.0, "elsewhere it stays where it is");

    printf("== another font\n");
    host_check(h, lnv_scroll_area_scroll_to(ui, log, NAN, 4999992.0 * (double)row, false), "lnv_scroll_area_scroll_to");
    host_frame(h, 16u);
    reads = line_at(h, x, y + 1.0f, &box);
    check(reads == 4999992u, "a line in the middle");
    host_check(h, lnv_node_set_float(ui, log, LNV_PROP_FONT_SIZE, 17.0f), "fontSize");
    host_frame(h, 16u);
    host_settle(h);
    check(line_at(h, x, y + 1.0f, &box) == reads && box.h > row, "stays at the top when the font grows");
    for (i = 0; i < 12; ++i) {
        LnvRect next;
        const bool right = line_at(h, x, box.y + box.h + 1.0f, &next) == reads + (uint64_t)i + 1u;
        if (!right || !on_pixels(next.y, 1.5f) || !on_pixels(next.h, 1.5f) || fabsf(next.y - (box.y + box.h)) > 0.01f) break;
        box = next;
    }
    check(i == 12, "all lines are whole pixels high, one below the other, also at 150 %");
    host_check(h, lnv_node_set_float(ui, log, LNV_PROP_FONT_SIZE, 13.0f), "fontSize"); /* as in view.lnvl */
    host_frame(h, 16u);
    check(line_at(h, x, y + 1.0f, &box) == reads && fabsf(box.h - row) < 0.01f, "and when it is as before");
    box = lnv_node_window_bounds(ui, log);
    press(h, LNV_KEY_HOME, 0u);

    printf("== screen reader\n");
    press(h, LNV_KEY_DOWN, 0u);
    press(h, LNV_KEY_DOWN, 0u);
    part = lnv_ui_semantic_focused(ui);
    host_check(h, lnv_ui_semantic_info(ui, part, &info), "focused");
    check(info.base.role == LNV_ROLE_LIST_ITEM && info.pos_in_set == 3u && strcmp(info.base.name, "00000002  worker: nothing to do") == 0,
          "it reads the line of the caret");
    check((info.base.states & LNV_SEM_STATE_SELECTED) != 0u && fabsf(info.bounds_dip.y - (y + 2.0f * row)) < 0.01f,
          "knows where it is and that it is selected");
    part = lnv_ui_semantic_hit_test(ui, lnv_vec2(x, y + 4.5f * row));
    host_check(h, lnv_ui_semantic_action_ex(ui, part, LNV_SEM_ACTION_SELECT, NULL), "select");
    check(selected(h, log, 4u, 1u), "and can select another one");
    host_wheel(h, x, y, -10.0f, 0u);
    host_frame(h, 16u);
    host_settle(h);
    part = lnv_ui_semantic_focused(ui);
    check(lnv_ui_semantic_info(ui, part, &info) == LNV_OK && info.base.role == LNV_ROLE_LIST,
          "the focus is on the list while the caret is out of view");
    press(h, LNV_KEY_HOME, 0u);
    host_print_semantics(h, log, stdout);

    printf("== looks\n");
    for (i = 0; i < 3; ++i) {
        host_set_theme(h, themes[i]);
        host_frame(h, 16u);
        host_settle(h);
        save(h, pictures[i]);
    }

    part.node.id = 0u;
    host_check(h, lnv_node_focus(ui, part.node, LNV_FOCUS_PROGRAM), "no focus"); /* a disabled one cannot have it */
    host_frame(h, 16u);
    host_settle(h);
    picture = host_picture(h);
    host_check(h, lnv_node_set_bool(ui, log, LNV_PROP_ENABLED, false), "enabled");
    host_frame(h, 16u);
    host_settle(h);
    check(differ(h, &picture) > 1000u, "one can see that it is disabled");
    save(h, "log_view_disabled.png");
    host_check(h, lnv_node_set_bool(ui, log, LNV_PROP_ENABLED, true), "enabled");
    host_frame(h, 16u);
    host_settle(h);
    check(differ(h, &picture) == 0u, "and that it is not any more");
    host_check(h, lnv_node_focus(ui, log, LNV_FOCUS_PROGRAM), "focus");
    host_picture_free(&picture);

    printf("== line breaks in a line\n");
    app.odd = "one            two";
    host_check(h, log_view_set_source(ui, log, &source), "log_view_set_source");
    press(h, LNV_KEY_HOME, 0u);
    host_settle(h);
    picture = host_picture(h);
    app.odd = "one\r\n\v\f\x1C\x1D\x1E\xC2\x85\xE2\x80\xA9two";
    host_check(h, log_view_set_source(ui, log, &source), "log_view_set_source");
    press(h, LNV_KEY_HOME, 0u);
    host_settle(h);
    check(differ(h, &picture) == 0u, "are spaces, and the lines below stay where they are");
    host_check(h, lnv_ui_semantic_info(ui, lnv_ui_semantic_hit_test(ui, lnv_vec2(x, y + 1.5f * row)), &info), "a line");
    check(strcmp(info.base.name, "one            two") == 0, "also for a screen reader");
    host_picture_free(&picture);

    printf("== shorter source before the next frame\n");
    {
        LnvSemanticId kids[32];
        LnvSemanticId old_last;
        uint32_t count, k;
        bool all_in_range = true;
        press(h, LNV_KEY_END, 0u);
        old_last = lnv_semantic_id_virtual(log, lnv_scroll_row_id(LINES - 1u));
        app.odd = NULL;
        app.limit = 5u;
        app.out_of_bounds = false;
        source.count = 5u;
        host_check(h, log_view_set_source(ui, log, &source), "log_view_set_source shorter");
        /* Query semantics immediately, before the next frame runs arrange (KI-1276). */
        count = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(log), kids, LNV_ARRAY_COUNT(kids));
        check(count == 5u && scroll_of(h, log).row_count == 5u, "ScrollArea row count shrinks at once");
        for (k = 0u; k < count && k < LNV_ARRAY_COUNT(kids); ++k) {
            if (lnv_ui_semantic_info(ui, kids[k], &info) != LNV_OK || info.pos_in_set == 0u || info.pos_in_set > 5u) {
                all_in_range = false;
            }
        }
        check(all_in_range && !app.out_of_bounds, "between-frame semantic query stays within the shorter source");
        check(lnv_ui_semantic_info(ui, old_last, &info) == LNV_ERR_NOT_FOUND && !app.out_of_bounds,
              "old row id returns NOT_FOUND without reading past end");
        app.limit = 0u;
        source.count = LINES;
        host_check(h, log_view_set_source(ui, log, &source), "log_view_set_source restore");
        press(h, LNV_KEY_HOME, 0u);
    }

    printf("== the application destroys it in its own event\n");
    host_check(h, lnv_node_on(ui, log, LNV_UI_EVENT_SELECTION_CHANGE, 0u, on_destroy, NULL, NULL), "lnv_node_on");
    host_mouse_down(h, x, y + 30.0f, 1u, 0u);
    host_mouse_move(h, x, y + 90.0f);
    host_mouse_up(h, x, y + 90.0f);
    press(h, LNV_KEY_END, 0u);
    check(!lnv_node_is_valid(ui, log), "and nothing happens after that");

    lnv_layout_instance_destroy(view);
    host_close(h);
    printf("%d failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
