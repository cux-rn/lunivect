/*
 * photo-folder: a window for photos.c, and what only a program can do: ask for a folder, the hotkey, the trash, its own folder.
 * SPDX-License-Identifier: MIT
 */
#include "photos.h"

#include "lnv_app_info.h"       /* made by lnv_add_app in examples/CMakeLists.txt */
#include "lunivect/app.h"
#include "lunivect/folders.h"
#include "lunivect/hotkeys.h"

#include <stdio.h>

typedef struct Program {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *window;
    Photos *photos;
} Program;

static void choose_folder(void *user)
{
    Program *g = (Program *)user;
    LnvFileDialogDesc fd = lnv_file_dialog_desc_default();
    fd.kind = LNV_FILE_DIALOG_FOLDER;
    fd.parent = lnv_window_platform(g->window);
    (void)lnv_platform_show_file_dialog(lnv_app_platform(g->app), &fd); /* the answer is an event, much later */
}

static LnvResult set_hotkey(void *user, bool on)
{
    static const LnvHotkey key = {1u, LNV_KEY_F9, LNV_MOD_CTRL | LNV_MOD_SHIFT, "show-window", "把图片窗口放到最前面"};
    LnvPlatform *platform = lnv_app_platform(((Program *)user)->app);
    LnvHotkeyState state = lnv_hotkey_state_default();
    LnvResult r = lnv_platform_hotkeys_set(platform, &key, on ? 1u : 0u);
    /* That the list was taken does not mean that the key works: another program can have it. BUSY: the desktop is still asking the user. */
    if (r == LNV_OK && on) r = lnv_platform_hotkey_state(platform, key.id, &state);
    return r == LNV_OK && on && state.result != LNV_ERR_BUSY ? state.result : r;
}

static bool on_event(void *user, LnvApp *app, const LnvEvent *e)
{
    Program *g = (Program *)user;
    LnvSettings *s = g->photos != NULL ? photos_settings(g->photos) : NULL;
    bool maximized;
    if (s == NULL) return false;
    switch (e->type) {
    case LNV_EVENT_FILE_DIALOG:
        if (e->u.dialog.path_count == 0u) break; /* cancelled */
        if (photos_open_folder(g->photos, e->u.dialog.paths[0]) != LNV_OK) fprintf(stderr, "photo-folder: %s\n", lnv_context_last_error(g->ctx));
        break;
    case LNV_EVENT_HOTKEY:
        (void)lnv_platform_window_raise(lnv_app_platform(app), lnv_window_platform(g->window), e->u.hotkey.activation_token);
        break;
    case LNV_EVENT_WINDOW_RESIZED:
        maximized = lnv_platform_window_is_maximized(lnv_window_platform(g->window));
        (void)lnv_settings_set_bool(s, LNV_SETTINGS_LAYER_USER, "maximized", maximized);
        if (maximized) break; /* what is kept is the size that the window goes back to */
        (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "width", e->u.window.width);
        (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "height", e->u.window.height);
        break;
    default:
        break;
    }
    return false; /* App does what it does anyway */
}

int main(void)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    PhotosHost host;
    Program g = {0};
    LnvStrBuf path;
    LnvResult r;

    lnv_strbuf_init(&path, NULL);
    if (lnv_context_create(NULL, &g.ctx) != LNV_OK) return 1;
    ad.app_name = LNV_APP_INFO_NAME;
    ad.app_id = LNV_APP_INFO_ID;
    ad.callbacks.user = &g;
    ad.callbacks.event = on_event;
    r = lnv_app_create(g.ctx, &ad, &g.app);
    wd.title = LNV_APP_INFO_NAME;
    wd.width = 980;
    wd.height = 720;
    wd.min_width = 720;
    wd.min_height = 420;
    wd.ui = true;
    wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN; /* until it has its size and its pictures */
    if (r == LNV_OK) r = lnv_window_create(g.app, &wd, &g.window);
    if (r == LNV_OK) r = lnv_folder_path(lnv_app_platform(g.app), LNV_FOLDER_CONFIG, LNV_APP_INFO_ID, &path); /* photos.c makes it */
    host.user = &g;
    host.choose_folder = choose_folder;
    host.set_hotkey = set_hotkey;
    host.trash = lnv_move_to_trash;
    if (r == LNV_OK) r = photos_create(g.ctx, lnv_window_ui(g.window), lnv_app_render2d(g.app), &host, lnv_strbuf_cstr(&path), &g.photos);
    if (r == LNV_OK) {
        char last[LNV_FS_MAX_PATH_BYTES] = "";
        int64_t width = wd.width, height = wd.height;
        bool maximized = false;
        (void)lnv_settings_get_i64(photos_settings(g.photos), "width", &width);
        (void)lnv_settings_get_i64(photos_settings(g.photos), "height", &height);
        (void)lnv_settings_get_bool(photos_settings(g.photos), "maximized", &maximized);
        (void)lnv_settings_get_string(photos_settings(g.photos), "folder", last, sizeof(last), NULL);
        if (last[0] != '\0') (void)photos_open_folder(g.photos, last); /* gone since then: nothing is open */
        (void)lnv_platform_window_set_size(lnv_window_platform(g.window), (int32_t)width, (int32_t)height);
        if (maximized) (void)lnv_platform_window_maximize(lnv_window_platform(g.window));
        r = lnv_platform_window_show(lnv_window_platform(g.window));
    }
    if (r == LNV_OK) r = lnv_app_run(g.app);
    if (r != LNV_OK) fprintf(stderr, "photo-folder: %s: %s\n", lnv_result_name(r), lnv_context_last_error(g.ctx));
    photos_destroy(g.photos);
    lnv_window_destroy(g.window);
    lnv_app_destroy(g.app);
    lnv_strbuf_destroy(&path);
    lnv_context_destroy(g.ctx);
    return r == LNV_OK ? 0 : 1;
}
