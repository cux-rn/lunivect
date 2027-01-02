/*
 * examples/photo-folder: everything that it can do, in a folder of our own and without a window. What only the program has, the question
 * for a folder, the hotkey and the trash, is here a function that remembers having been called.
 * SPDX-License-Identifier: MIT
 */
#include "files_fixture.h"
#include "golden.h"
#include "lnv_test.h"
#include "photos.h"

#include "lunivect/collate.h"
#include "lunivect/core.h"
#include "lunivect/fs_watch.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d_text.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Fix {
    LnvContext *ctx;
    LnvGpuDevice *dev;           /* NULL: nothing is drawn */
    LnvRender2D *r2d;
    LnvTextEngine *te;
    LnvUi *ui;
    Photos *photos;
    FilesFolder *folder;
    PhotosHost host;
    int64_t now;
    uint32_t asked;              /* for a folder */
    uint32_t hotkey_calls;
    bool hotkey_on;
    LnvResult hotkey_result;
} Fix;

/* The trash of a test: the file goes, if it is one of ours. */
static char trashed[512];
static uint32_t trash_calls;
static LnvResult trash_result;

static LnvResult to_trash(const char *path)
{
    ++trash_calls;
    (void)snprintf(trashed, sizeof(trashed), "%s", path);
    if (trash_result != LNV_OK) return trash_result;
    LNV_CHECK(files_folder_now[0] != '\0' && strncmp(path, files_folder_now, strlen(files_folder_now)) == 0);
    return files_remove(path) ? LNV_OK : LNV_ERR_NOT_FOUND;
}

static void on_choose(void *user) { ++((Fix *)user)->asked; }

static LnvResult on_hotkey(void *user, bool on)
{
    Fix *f = (Fix *)user;
    ++f->hotkey_calls;
    if (f->hotkey_result == LNV_OK) f->hotkey_on = on;
    return f->hotkey_result;
}

static void frame(Fix *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += 16 * LNV_NS_PER_MS;
    fi.width = 980.0f;
    fi.height = 720.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void frames(Fix *f, uint32_t n)
{
    while (n-- > 0u) frame(f);
}

/* The program is started; the folder of ours has the pictures in "photos" and the files of the program in "config". */
static void begin(Fix *f, FilesFolder *folder, bool draws)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    f->folder = folder;
    LNV_REQUIRE(lnv_context_create(NULL, &f->ctx) == LNV_OK);
    if (draws) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
#if !defined(__APPLE__)
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        LNV_REQUIRE(lnv_gpu_device_create(f->ctx, &gd, &f->dev) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_create(f->dev, NULL, &f->r2d) == LNV_OK);
    }
    LNV_REQUIRE(lnv_text_engine_create(f->ctx, NULL, &f->te) == LNV_OK);
    ud.render2d = f->r2d;
    ud.text = f->te;
    LNV_REQUIRE(lnv_ui_create(f->ctx, &ud, &f->ui) == LNV_OK);
    f->host.user = f;
    f->host.choose_folder = on_choose;
    f->host.set_hotkey = on_hotkey;
    f->host.trash = to_trash;
    trash_calls = 0u;
    trash_result = LNV_OK;
    LNV_REQUIRE(photos_create(f->ctx, f->ui, f->r2d, &f->host, files_in(folder, "config"), &f->photos) == LNV_OK);
    frames(f, 2u);
}

static void end(Fix *f)
{
    photos_destroy(f->photos);
    lnv_ui_destroy(f->ui);
    lnv_text_engine_destroy(f->te);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
}

/* ==== Looking ================================================================================ */

/* The dialog, if it is open: it is not under the root, but it has the focus. */
static LnvNode dialog(const Fix *f)
{
    LnvNode n = lnv_ui_focused(f->ui);
    while (n.id != 0u && lnv_node_widget(f->ui, n) != LNV_WIDGET_DIALOG) n = lnv_node_parent(f->ui, n);
    return n;
}

static LnvNode find(const Fix *f, const char *name)
{
    LnvNode n = lnv_ui_find(f->ui, lnv_ui_root(f->ui), name);
    const LnvNode d = dialog(f);
    if (n.id == 0u && d.id != 0u) n = lnv_ui_find(f->ui, d, name);
    if (n.id == 0u) lnv_test_failf(__FILE__, __LINE__, "there is no %s", name);
    return n;
}

static const char *text_of(const Fix *f, LnvNode n)
{
    static char text[8][256];
    static uint32_t at;
    LnvValue v;
    at = (at + 1u) % 8u;
    text[at][0] = '\0';
    if (lnv_node_get(f->ui, n, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING) {
        (void)snprintf(text[at], sizeof(text[at]), "%.*s", (int)v.u.str.len, v.u.str.ptr);
    }
    return text[at];
}

static void check_text(const Fix *f, int line, const char *name, const char *want)
{
    const char *got = text_of(f, find(f, name));
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "%s is \"%s\", not \"%s\"", name, got, want);
}
#define CHECK_TEXT(f, name, want) check_text(f, __LINE__, name, want)

static bool checked(const Fix *f, const char *name)
{
    LnvValue v;
    return lnv_node_get(f->ui, find(f, name), LNV_PROP_CHECKED, &v) == LNV_OK && v.u.b;
}

static bool shown(const Fix *f, const char *name) { return lnv_node_window_bounds(f->ui, find(f, name)).w > 0.0f; }

/* A command that is off must not do anything; its button shows that. */
static bool command_on(const Fix *f, const char *name)
{
    LnvCommand c;
    LNV_CHECK_OK(lnv_ui_find_command(f->ui, name, find(f, "photos"), &c));
    return lnv_ui_command_is_enabled(f->ui, c);
}

typedef struct Row {
    LnvNode node, image;
    LnvRect at;
    char name[128];
    bool picture;
} Row;

/* The tiles under `n`: a Column of an Image and two Texts. */
static uint32_t rows_under(const Fix *f, LnvNode n, Row *out, uint32_t count, uint32_t max)
{
    LnvNode c;
    for (c = lnv_node_first_child(f->ui, n); c.id != 0u; c = lnv_node_next_sibling(f->ui, c)) {
        const LnvNode image = lnv_node_first_child(f->ui, c);
        if (image.id != 0u && lnv_node_widget(f->ui, image) == LNV_WIDGET_IMAGE && lnv_node_child_count(f->ui, c) == 3u && count < max) {
            Row *r = &out[count];
            LnvValue v;
            uint32_t i;
            r->node = c;
            r->image = image;
            r->at = lnv_node_window_bounds(f->ui, c);
            r->picture = lnv_node_get(f->ui, image, LNV_PROP_SOURCE, &v) == LNV_OK && v.u.image.id != 0u;
            (void)snprintf(r->name, sizeof(r->name), "%s", text_of(f, lnv_node_next_sibling(f->ui, image)));
            if (r->at.w <= 0.0f) continue;
            for (i = count++; i > 0u && (out[i].at.y < out[i - 1u].at.y || (out[i].at.y == out[i - 1u].at.y && out[i].at.x < out[i - 1u].at.x)); --i) {
                const Row t = out[i];
                out[i] = out[i - 1u];
                out[i - 1u] = t;
            }
        } else {
            count = rows_under(f, c, out, count, max);
        }
    }
    return count;
}

static uint32_t rows(const Fix *f, Row *out, uint32_t max) { return rows_under(f, find(f, "photos"), out, 0u, max); }

/* The names in the order of the window, with a space between them. */
static const char *names(const Fix *f)
{
    static char text[1024];
    Row r[16];
    const uint32_t n = rows(f, r, 16u);
    size_t at = 0u;
    uint32_t i;
    text[0] = '\0';
    for (i = 0u; i < n; ++i) at = lnv_test_addf(text, sizeof(text), at, "%s%s", i > 0u ? " " : "", r[i].name);
    return text;
}

static void check_names(const Fix *f, int line, const char *want)
{
    const char *got = names(f);
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "the window shows \"%s\", not \"%s\"", got, want);
}
#define CHECK_NAMES(f, want) check_names(f, __LINE__, want)

/* ==== Doing ================================================================================== */

static void pointer(Fix *f, LnvEventType type, float x, float y, uint32_t clicks)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? 0u : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = clicks;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static void click_node(Fix *f, LnvNode n, uint32_t clicks)
{
    const LnvRect b = lnv_node_window_bounds(f->ui, n);
    uint32_t i;
    pointer(f, LNV_EVENT_POINTER_MOVE, b.x + b.w * 0.5f, b.y + b.h * 0.5f, 0u);
    frame(f);
    for (i = 1u; i <= clicks; ++i) {
        pointer(f, LNV_EVENT_POINTER_DOWN, b.x + b.w * 0.5f, b.y + b.h * 0.5f, i);
        frame(f);
        pointer(f, LNV_EVENT_POINTER_UP, b.x + b.w * 0.5f, b.y + b.h * 0.5f, i);
        frame(f);
    }
    frames(f, 2u);
}

static void click(Fix *f, const char *name) { click_node(f, find(f, name), 1u); }

static void click_photo(Fix *f, const char *name, uint32_t clicks)
{
    Row r[16];
    const uint32_t n = rows(f, r, 16u);
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        if (strcmp(r[i].name, name) != 0) continue;
        click_node(f, r[i].node, clicks);
        return;
    }
    lnv_test_failf(__FILE__, __LINE__, "there is no tile %s", name);
}

static void key(Fix *f, LnvKey k, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = k;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    frame(f);
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    frames(f, 2u);
}

#if defined(__APPLE__)
#define PRIMARY LNV_MOD_SUPER
#else
#define PRIMARY LNV_MOD_CTRL
#endif

static void type(Fix *f, const char *text) /* instead of what is there */
{
    LnvEvent ev;
    key(f, 'a', PRIMARY);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = f->now;
    ev.u.text.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    frames(f, 2u);
}

/* What another thread has found comes with one of the next frames. */
static bool wait_names(Fix *f, const char *want)
{
    const int64_t until = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    while (strcmp(names(f), want) != 0) {
        if (lnv_time_now_ns() > until) return false;
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
        frame(f);
    }
    return true;
}

/* ==== The folder ============================================================================= */

/* A picture of one colour with a light edge, and the age of the file. */
static void paint(const FilesFolder *folder, const char *name, uint32_t w, uint32_t h, LnvColor8 color, int64_t age_s)
{
    unsigned char *px = (unsigned char *)malloc((size_t)w * h * 4u);
    char relative[160];
    const char *path;
    uint32_t x, y;
    LNV_REQUIRE(px != NULL);
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            unsigned char *p = px + ((size_t)y * w + x) * 4u;
            const bool edge = x < 6u || y < 6u || x + 6u >= w || y + 6u >= h;
            p[0] = edge ? 240u : color.r;
            p[1] = edge ? 240u : color.g;
            p[2] = edge ? 240u : color.b;
            p[3] = color.a;
        }
    }
    (void)snprintf(relative, sizeof(relative), "photos/%s", name);
    path = files_in(folder, relative);
    LNV_CHECK(golden_png_write(path, px, w, h));
    LNV_CHECK(files_set_time(path, (INT64_C(1798761600) - age_s) * LNV_NS_PER_SEC)); /* 2027-01-01 */
    free(px);
}

#define A_YI  "\xE9\x98\xBF\xE5\xA7\xA8.png"  /* 阿姨 */
#define BEI   "\xE5\x8C\x97\xE4\xBA\xAC.png"  /* 北京 */

static void make_photos(FilesFolder *folder, const char *tag)
{
    LNV_REQUIRE(files_folder_begin(folder, tag));
    LNV_REQUIRE(files_make_dir(files_in(folder, "photos")));
    paint(folder, "10.png", 90u, 60u, lnv_color8(200u, 40u, 40u, 255u), 400);
    paint(folder, "2.png", 60u, 90u, lnv_color8(40u, 160u, 60u, 255u), 300);
    paint(folder, BEI, 80u, 80u, lnv_color8(40u, 80u, 200u, 255u), 200);
    paint(folder, A_YI, 120u, 70u, lnv_color8(220u, 160u, 30u, 255u), 100);
    LNV_CHECK(files_put(files_in(folder, "photos/notes.txt"), "not a picture"));
    LNV_CHECK(files_put(files_in(folder, "photos/.hidden.png"), "not shown"));
    LNV_CHECK(files_make_dir(files_in(folder, "photos/folder.png")));
}

/* 阿 is before 北 where the system knows the order of Chinese; by their numbers it is the other way round. */
static const char *by_name(void)
{
    static int knows = -1;
    if (knows < 0) {
        LnvCollatorDesc cd = lnv_collator_desc_default();
        LnvCollator *c = NULL;
        cd.language = "zh-CN";
        LNV_CHECK_OK(lnv_collator_create(&cd, &c));
        knows = lnv_collator_compare(c, lnv_str_from_cstr(A_YI), lnv_str_from_cstr(BEI)) < 0 ? 1 : 0;
#if defined(_WIN32) || defined(__APPLE__)
        LNV_CHECK_EQ_INT(knows, 1);
#endif
        lnv_collator_destroy(c);
    }
    return knows ? "2.png 10.png " A_YI " " BEI : "2.png 10.png " BEI " " A_YI;
}

/* ==== The tests ============================================================================== */

static void test_browse(void)
{
    FilesFolder folder;
    Fix f;
    make_photos(&folder, "photo_browse");
    begin(&f, &folder, false);
    CHECK_NAMES(&f, "");
    LNV_CHECK(command_on(&f, "photos.open") && !command_on(&f, "photos.rename") && !command_on(&f, "photos.trash"));
    LNV_CHECK(!command_on(&f, "photos.undo") && !command_on(&f, "photos.redo") && !command_on(&f, "view.close"));
    click(&f, "open");
    LNV_CHECK_EQ_U64(f.asked, 1u);

    LNV_CHECK_EQ_INT(photos_open_folder(f.photos, files_in(&folder, "nothing")), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos/../photos/")));
    frames(&f, 3u);
    CHECK_NAMES(&f, by_name());
    CHECK_TEXT(&f, "count", "4 张");
    CHECK_TEXT(&f, "folder", files_in(&folder, "photos"));
    LNV_CHECK_EQ_INT(photos_open_folder(f.photos, files_in(&folder, "nothing")), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos"))); /* once more */
    frames(&f, 3u);
    CHECK_NAMES(&f, by_name()); /* and the old one is still there */

    click(&f, "byDate");
    CHECK_NAMES(&f, A_YI " " BEI " 2.png 10.png");
    click_photo(&f, "2.png", 1u);
    LNV_CHECK(command_on(&f, "photos.rename") && command_on(&f, "photos.trash") && !shown(&f, "viewer"));
    click(&f, "byDate"); /* in another order the same one is selected */
    CHECK_NAMES(&f, by_name());
    LNV_CHECK(lnv_list_view_is_selected(f.ui, find(&f, "photos"), 0u));
    click(&f, "byDate");

    /* It remembers the order and the folder. */
    end(&f);
    begin(&f, &folder, false);
    LNV_CHECK(checked(&f, "byDate"));
    {
        char last[512] = "";
        LNV_CHECK_OK(lnv_settings_get_string(photos_settings(f.photos), "folder", last, sizeof(last), NULL));
        LNV_CHECK(strcmp(last, files_in(&folder, "photos")) == 0);
        LNV_CHECK_OK(photos_open_folder(f.photos, last));
    }
    frames(&f, 3u);
    CHECK_NAMES(&f, A_YI " " BEI " 2.png 10.png");
    end(&f);
    files_folder_end(&folder);
}

static void test_view(void)
{
    FilesFolder folder;
    Fix f;
    make_photos(&folder, "photo_view");
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    click_photo(&f, "2.png", 2u);
    LNV_CHECK(shown(&f, "viewer"));
    CHECK_TEXT(&f, "viewName", "2.png");
    LNV_CHECK(!command_on(&f, "view.previous") && command_on(&f, "view.next"));
    key(&f, LNV_KEY_RIGHT, 0u);
    CHECK_TEXT(&f, "viewName", "10.png");
    key(&f, LNV_KEY_LEFT, 0u);
    CHECK_TEXT(&f, "viewName", "2.png");
    key(&f, LNV_KEY_LEFT, 0u); /* it is the first */
    CHECK_TEXT(&f, "viewName", "2.png");
    click(&f, "next");
    click(&f, "next");
    click(&f, "next");
    LNV_CHECK(!command_on(&f, "view.next"));
    click(&f, "next"); /* off */
    LNV_CHECK(strncmp(text_of(&f, find(&f, "viewInfo")), "4 / 4", 5u) == 0);
    key(&f, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK(!shown(&f, "viewer"));
    LNV_CHECK(lnv_list_view_is_selected(f.ui, find(&f, "photos"), 3u)); /* the list has gone along */
    click_photo(&f, "10.png", 2u);
    click(&f, "close");
    LNV_CHECK(!shown(&f, "viewer"));
    end(&f);
    files_folder_end(&folder);
}

static void test_rename(void)
{
    FilesFolder folder;
    Fix f;
    make_photos(&folder, "photo_rename");
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    click_photo(&f, "2.png", 2u);
    click(&f, "heart");
    key(&f, LNV_KEY_ESCAPE, 0u);

    key(&f, LNV_KEY_F2, 0u);
    LNV_CHECK(lnv_dialog_is_open(f.ui, dialog(&f)));
    LNV_CHECK(strcmp(text_of(&f, find(&f, "newName")), "2") == 0); /* without the ending, which stays */
    key(&f, LNV_KEY_DELETE, 0u); /* the name, which is selected, and not the file */
    LNV_CHECK_EQ_U64(trash_calls, 0u);
    LNV_CHECK(strcmp(text_of(&f, find(&f, "newName")), "") == 0);
    LNV_CHECK_OK(lnv_node_focus(f.ui, find(&f, "renameOk"), LNV_FOCUS_PROGRAM));
    key(&f, LNV_KEY_DELETE, 0u); /* nor from a button: the command is one of the window behind the dialog */
    LNV_CHECK_EQ_U64(trash_calls, 0u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, find(&f, "newName"), LNV_FOCUS_PROGRAM));
    type(&f, "10");
    key(&f, LNV_KEY_RETURN, 0u);
    CHECK_TEXT(&f, "renameError", "已经有这个名字了");
    LNV_CHECK(files_exists(files_in(&folder, "photos/2.png")) && files_exists(files_in(&folder, "photos/10.png")));
    type(&f, "../2");
    click(&f, "renameOk");
    CHECK_TEXT(&f, "renameError", "这个名字不能用");
    type(&f, "30");
    click(&f, "renameOk");
    LNV_CHECK(!files_exists(files_in(&folder, "photos/2.png")) && files_exists(files_in(&folder, "photos/30.png")));
    LNV_CHECK(strncmp(names(&f), "10.png 30.png", 13u) == 0);
    LNV_CHECK(lnv_list_view_is_selected(f.ui, find(&f, "photos"), 1u)); /* it is still the one that is selected */
    LNV_CHECK(command_on(&f, "photos.undo") && !command_on(&f, "photos.redo"));

    click_photo(&f, "30.png", 2u); /* and the heart has gone with it */
    CHECK_TEXT(&f, "heart", "♥ 喜欢");
    key(&f, LNV_KEY_ESCAPE, 0u);
    key(&f, 'z', PRIMARY);
    LNV_CHECK(files_exists(files_in(&folder, "photos/2.png")) && !files_exists(files_in(&folder, "photos/30.png")));
    CHECK_NAMES(&f, by_name());
    LNV_CHECK(!command_on(&f, "photos.undo") && command_on(&f, "photos.redo"));
    key(&f, 'z', PRIMARY | LNV_MOD_SHIFT);
    LNV_CHECK(files_exists(files_in(&folder, "photos/30.png")));
    LNV_CHECK(files_remove(files_in(&folder, "photos/30.png"))); /* another program is faster */
    key(&f, 'z', PRIMARY);
    LNV_CHECK(!files_exists(files_in(&folder, "photos/2.png")));

    click_photo(&f, "10.png", 1u); /* in another folder there is nothing to undo */
    key(&f, LNV_KEY_F2, 0u);
    type(&f, "31");
    key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK(files_exists(files_in(&folder, "photos/31.png")) && command_on(&f, "photos.undo"));
    LNV_CHECK_OK(photos_open_folder(f.photos, folder.path));
    frames(&f, 3u);
    LNV_CHECK(!command_on(&f, "photos.undo") && !command_on(&f, "photos.redo"));
    key(&f, 'z', PRIMARY);
    LNV_CHECK(files_exists(files_in(&folder, "photos/31.png")) && !files_exists(files_in(&folder, "photos/10.png")));
    end(&f);
    files_folder_end(&folder);
}

static void test_trash(void)
{
    FilesFolder folder;
    Fix f;
    make_photos(&folder, "photo_trash");
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    key(&f, LNV_KEY_DELETE, 0u); /* nothing is selected */
    LNV_CHECK_EQ_U64(trash_calls, 0u);
    click_photo(&f, "2.png", 1u);
    trash_result = LNV_ERR_BUSY;
    key(&f, LNV_KEY_DELETE, 0u);
    LNV_CHECK_EQ_U64(trash_calls, 1u);
    CHECK_NAMES(&f, by_name());
    trash_result = LNV_OK;
    key(&f, LNV_KEY_DELETE, 0u);
    LNV_CHECK_EQ_U64(trash_calls, 2u);
    LNV_CHECK(strcmp(trashed, files_in(&folder, "photos/2.png")) == 0);
    CHECK_NAMES(&f, by_name() + 6u);
    LNV_CHECK(lnv_list_view_is_selected(f.ui, find(&f, "photos"), 0u)); /* the next one */
    click_photo(&f, "10.png", 2u);
    key(&f, LNV_KEY_DELETE, 0u); /* while it is open */
    LNV_CHECK(shown(&f, "viewer") && strncmp(text_of(&f, find(&f, "viewInfo")), "1 / 2", 5u) == 0);
    key(&f, LNV_KEY_DELETE, 0u);
    key(&f, LNV_KEY_DELETE, 0u);
    LNV_CHECK(!shown(&f, "viewer"));
    CHECK_NAMES(&f, "");
    LNV_CHECK_EQ_U64(trash_calls, 5u);
    LNV_CHECK(files_exists(files_in(&folder, "photos/notes.txt")) && files_exists(files_in(&folder, "photos/.hidden.png")));
    end(&f);
    files_folder_end(&folder);
}

/* Other programs work in the folder at the same time. */
static void test_changes(void)
{
    FilesFolder folder;
    Fix f;
    make_photos(&folder, "photo_changes");
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos"))); /* again: it is still watched */
    frames(&f, 3u);
    click_photo(&f, "10.png", 2u);
    LNV_CHECK(files_remove(files_in(&folder, "photos/2.png")));
    LNV_CHECK(wait_names(&f, by_name() + 6u));
    LNV_CHECK(shown(&f, "viewer") && strncmp(text_of(&f, find(&f, "viewInfo")), "1 / 3", 5u) == 0);
    LNV_CHECK(files_remove(files_in(&folder, "photos/10.png"))); /* the open one */
    LNV_CHECK(wait_names(&f, by_name() + 13u));
    LNV_CHECK(!shown(&f, "viewer"));
    paint(&folder, "1.png", 20u, 20u, lnv_color8(0u, 0u, 0u, 255u), 0);
    LNV_CHECK(files_remove(files_in(&folder, "photos/" A_YI)) && files_remove(files_in(&folder, "photos/" BEI)));
    LNV_CHECK(wait_names(&f, "1.png"));
    end(&f);
    files_folder_end(&folder);
}

static void test_hotkey(void)
{
    FilesFolder folder;
    Fix f;
    make_photos(&folder, "photo_hotkey");
    begin(&f, &folder, false);
    LNV_CHECK(!checked(&f, "hotkey") && f.hotkey_calls == 0u); /* nobody has asked for it */
    f.hotkey_result = LNV_ERR_ALREADY_EXISTS;
    click(&f, "hotkey");
    LNV_CHECK(!checked(&f, "hotkey") && f.hotkey_calls == 1u); /* the box does not say what is not so */
    f.hotkey_result = LNV_OK;
    click(&f, "hotkey");
    LNV_CHECK(checked(&f, "hotkey") && f.hotkey_on);
    end(&f);
    begin(&f, &folder, false);
    LNV_CHECK(checked(&f, "hotkey") && f.hotkey_on && f.hotkey_calls == 1u);
    click(&f, "hotkey");
    LNV_CHECK(!checked(&f, "hotkey") && !f.hotkey_on);
    end(&f);
    begin(&f, &folder, false);
    LNV_CHECK(f.hotkey_calls == 0u);
    end(&f);
    files_folder_end(&folder);
}

/* A file of hearts that somebody has broken is not written over, and the program still runs. */
static void test_hearts(void)
{
    FilesFolder folder;
    Fix f;
    char file[64];
    const char *path;
    make_photos(&folder, "photo_hearts");
    path = files_in(&folder, "photos");
    (void)snprintf(file, sizeof(file), "config/hearts-%016llx.json", (unsigned long long)lnv_hash_bytes(path, strlen(path), 0u));
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    click_photo(&f, "10.png", 2u);
    CHECK_TEXT(&f, "heart", "♡ 喜欢");
    click(&f, "heart");
    CHECK_TEXT(&f, "heart", "♥ 喜欢");
    LNV_CHECK(files_exists(files_in(&folder, file)));
    end(&f);
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    click_photo(&f, "10.png", 2u);
    CHECK_TEXT(&f, "heart", "♥ 喜欢");
    click(&f, "heart");
    CHECK_TEXT(&f, "heart", "♡ 喜欢");
    end(&f);

    LNV_CHECK(files_put(files_in(&folder, file), "[\"2.png\", "));
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    click_photo(&f, "10.png", 2u);
    click(&f, "heart");
    LNV_CHECK(files_has(files_in(&folder, file), "[\"2.png\", "));
    end(&f);
    LNV_CHECK(files_put(files_in(&folder, file), "[7, \"10.png\", \"gone.png\", null, {\"a\": []}]"));
    begin(&f, &folder, false);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    click_photo(&f, "10.png", 2u);
    CHECK_TEXT(&f, "heart", "♥ 喜欢");
    end(&f);
    files_folder_end(&folder);
}

#if defined(LNV_PHOTO_FOLDER_DRAWS)
/* Draws the window into a file to look at; `out_color`, if there is one, gets the colour at `at`. */
static void draw(Fix *f, const char *name, LnvVec2 at, LnvColor8 *out_color)
{
    enum { W = 980, H = 720 };
    const size_t row = ((size_t)W * 4u + 255u) & ~(size_t)255u;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvRender2DTarget rt;
    LnvGpuTextureRegion region;
    LnvGpuTexture tex;
    LnvGpuBuffer back;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvCanvas *canvas = NULL;
    unsigned char *raw = (unsigned char *)malloc(row * H), *rgba = (unsigned char *)malloc((size_t)W * H * 4u);
    char relative[96], path[512];
    uint32_t y;
    LNV_REQUIRE(raw != NULL && rgba != NULL);
    frame(f);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f->dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)row * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f->dev, &bd, NULL, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.0f;
    rt.time_ns = f->now;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    memset(&region, 0, sizeof(region));
    region.width = W;
    region.height = H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &region, back, 0u, (uint32_t)row);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, back, 0u, raw, (uint64_t)row * H) == LNV_OK);
    for (y = 0u; y < H; ++y) memcpy(rgba + (size_t)y * W * 4u, raw + (size_t)y * row, (size_t)W * 4u);
    golden_prepare_out_dir("photo-folder");
    (void)snprintf(relative, sizeof(relative), "photo-folder/%s.png", name);
    LNV_REQUIRE(golden_out_path(path, sizeof(path), relative));
    LNV_CHECK(golden_png_write(path, rgba, W, H));
    if (out_color != NULL && at.x >= 0.0f && at.y >= 0.0f && at.x < (float)W && at.y < (float)H) {
        const unsigned char *px = rgba + ((size_t)at.y * W + (size_t)at.x) * 4u;
        *out_color = lnv_color8(px[0], px[1], px[2], px[3]);
    }
    free(raw);
    free(rgba);
    lnv_gpu_buffer_destroy(f->dev, back);
    lnv_gpu_texture_destroy(f->dev, tex);
}

static uint32_t picture_count(const Fix *f)
{
    Row r[16];
    uint32_t n = rows(f, r, 16u), i, with = 0u;
    for (i = 0u; i < n; ++i) with += r[i].picture ? 1u : 0u;
    return with;
}

static bool wait_pictures(Fix *f, uint32_t want)
{
    const int64_t until = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    while (picture_count(f) != want) {
        if (lnv_time_now_ns() > until) return false;
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
        frame(f);
    }
    return true;
}

static uint64_t source_of(const Fix *f, LnvNode n)
{
    LnvValue v;
    return lnv_node_get(f->ui, n, LNV_PROP_SOURCE, &v) == LNV_OK ? v.u.image.id : 0u;
}

/* Which of the six tiles has this name; 6 if there are not six, or none has it. */
static uint32_t row_of(const Fix *f, Row *r, const char *name)
{
    uint32_t i = 0u;
    if (rows(f, r, 16u) != 6u) return 6u;
    while (i < 6u && strcmp(r[i].name, name) != 0) ++i;
    return i;
}

/* With the pictures: they come from other threads, and each one goes again when its tile does. */
static void test_pictures(void)
{
    FilesFolder folder;
    Fix f;
    Row r[16];
    LnvRender2DImage image = {0}, old[6];
    uint64_t before;
    uint32_t i, w = 0u, h = 0u;
    make_photos(&folder, "photo_pictures");
    LNV_CHECK(files_put(files_in(&folder, "photos/broken.png"), "nothing of a picture"));
    paint(&folder, "half #1 100%.png", 64u, 64u, lnv_color8(200u, 0u, 200u, 128u), 50); /* in an address these mean something */
    begin(&f, &folder, true);
    LNV_CHECK_OK(photos_open_folder(f.photos, files_in(&folder, "photos")));
    frames(&f, 3u);
    LNV_CHECK(wait_pictures(&f, 5u)); /* all but the broken one */
    click_photo(&f, "10.png", 1u);
    frames(&f, 30u);
    LNV_REQUIRE((i = row_of(&f, r, "half #1 100%.png")) < 6u);
    { /* half of (200, 0, 200) over white */
        const LnvRect at = lnv_node_window_bounds(f.ui, r[i].image);
        LnvColor8 c = lnv_color8(0u, 0u, 0u, 0u);
        draw(&f, "grid", lnv_vec2(at.x + at.w * 0.5f, at.y + at.h * 0.5f), &c);
        LNV_CHECK(c.r > 222u && c.r < 232u && c.g > 122u && c.g < 132u && c.b > 222u && c.b < 232u);
    }
    click_photo(&f, "10.png", 2u);
    for (i = 0u; i < 2000u && source_of(&f, find(&f, "picture")) == 0u; ++i) {
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
        frame(&f);
    }
    LNV_CHECK(source_of(&f, find(&f, "picture")) != 0u);
    frames(&f, 30u);
    draw(&f, "view", lnv_vec2(0.0f, 0.0f), NULL);
    key(&f, LNV_KEY_F2, 0u);
    frames(&f, 30u);
    draw(&f, "rename", lnv_vec2(0.0f, 0.0f), NULL);
    key(&f, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(dialog(&f).id, 0u);
    LNV_CHECK(shown(&f, "viewer")); /* Escape closes one thing */
    key(&f, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(source_of(&f, find(&f, "picture")), 0u);

    /* Another picture under the same name. */
    LNV_REQUIRE((i = row_of(&f, r, "10.png")) < 6u);
    before = source_of(&f, r[i].image);
    paint(&folder, "10.png", 40u, 40u, lnv_color8(0u, 0u, 0u, 255u), 10);
    for (i = 0u; i < 2000u; ++i) {
        uint32_t k;
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
        frame(&f);
        LNV_REQUIRE((k = row_of(&f, r, "10.png")) < 6u);
        image.id = source_of(&f, r[k].image);
        if (image.id != 0u && image.id != before) break;
    }
    LNV_CHECK(i < 2000u);
    LNV_CHECK(wait_pictures(&f, 5u));
    LNV_REQUIRE((i = row_of(&f, r, "10.png")) < 6u);
    { /* black, as the file is now, and not the red that the provider still knew. One write can be reported more than once, and
       * each time the tile is empty for a moment. */
        const LnvRect at = lnv_node_window_bounds(f.ui, r[i].image);
        const int64_t until = lnv_time_now_ns() + 5 * LNV_NS_PER_SEC;
        LnvColor8 c = lnv_color8(255u, 255u, 255u, 255u);
        for (;;) {
            draw(&f, "changed", lnv_vec2(at.x + at.w * 0.5f, at.y + at.h * 0.5f), &c);
            if ((c.r < 20u && c.g < 20u && c.b < 20u) || lnv_time_now_ns() > until) break;
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(c.r < 20u && c.g < 20u && c.b < 20u);
    }
    LNV_REQUIRE(rows(&f, r, 16u) == 6u);
    LNV_CHECK_OK(photos_open_folder(f.photos, folder.path)); /* one without pictures */
    for (i = 0u; i < 6u; ++i) old[i].id = r[i].picture ? source_of(&f, r[i].image) : 0u;
    frames(&f, 3u);
    CHECK_NAMES(&f, "");
    for (i = 0u; i < 6u; ++i) LNV_CHECK(old[i].id == 0u || lnv_render2d_image_size(f.r2d, old[i], &w, &h) != LNV_OK); /* gone with the tiles */
    end(&f);
    files_folder_end(&folder);
}
#endif

LNV_TEST_SUITE(photo_folder) = {
    {"photo_folder.browse", test_browse},
    {"photo_folder.view", test_view},
    {"photo_folder.rename", test_rename},
    {"photo_folder.trash", test_trash},
    {"photo_folder.changes", test_changes},
    {"photo_folder.hotkey", test_hotkey},
    {"photo_folder.hearts", test_hearts},
#if defined(LNV_PHOTO_FOLDER_DRAWS)
    {"photo_folder.pictures", test_pictures},
#endif
};
LNV_TEST_SUITE_COUNT(photo_folder);

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(photo_folder),
    };
    return lnv_test_run(suites, 1u, argc, argv);
}
