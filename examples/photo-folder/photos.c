/*
 * photo-folder: the pictures of a folder as tiles, in the order of their names or dates; open one, give it another name, take that back,
 * move it to the trash. The window is photo-folder.lnvl, the program around it main.c.
 * SPDX-License-Identifier: MIT
 *
 * Everything here happens on the thread of the UI. What works on other threads, the watch of the folder and the provider of the pictures,
 * only wakes it (photos_wake); then it asks both what there is.
 */
#include "photos.h"

#include "lunivect/collate.h"
#include "lunivect/core.h"
#include "lunivect/fs_watch.h"
#include "lunivect/image_provider.h"
#include "lunivect/layout.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static const unsigned char window_layout[] = {
#include "photo-folder.lnvl.inc" /* the bytes of the file, see examples/CMakeLists.txt */
};

typedef struct Photo {
    const char *name;        /* in the arena of the list */
    uint64_t key;            /* made of the name: when the folder is listed again, the list view finds its selected row by it */
    int64_t modified_ns;
    uint64_t bytes;
    uint32_t rank;           /* its place in the order of the names */
    bool heart;
} Photo;

typedef struct PhotoList {
    LnvArena arena;          /* the items and their names: gone all at once when the folder is listed again */
    Photo *items;
    uint32_t count;
} PhotoList;

/* An Image node and what is shown in it. The node only borrows the image. */
typedef struct Picture {
    LnvNode node;
    LnvImageReqId request;   /* 0: nothing is on its way */
    LnvRender2DImage image;
} Picture;

typedef struct Tile {
    struct Tile *next;
    Picture picture;
    LnvNode name, date;
} Tile;

enum { CMD_OPEN, CMD_UNDO, CMD_REDO, CMD_RENAME, CMD_TRASH, CMD_PREVIOUS, CMD_NEXT, CMD_CLOSE, CMD_COUNT };

struct Photos {
    LnvListModel model;      /* stays the first member: the list view hands out a pointer to it, and that is a pointer to this */
    LnvListModelChangedFn changed;
    void *changed_user;

    LnvContext *ctx;
    LnvUi *ui;
    LnvRender2D *render2d;
    PhotosHost host;
    LnvAtomicU32 woken;      /* 1: a wake-up is on its way to the thread of the UI */

    LnvArena keep;           /* small things that are needed until the end: tiles and what the undo stack remembers */
    LnvStrBuf scratch, address; /* see path_of, address_of */
    LnvStrBuf private_folder;
    LnvSettings *settings;
    LnvUndoStack *undo;
    LnvCollator *collator;
    LnvStore *store;
    LnvImageProvider *provider;
    LnvFsWatch *watch;
    LnvLayoutInstance *window;
    LnvNode browser, list, viewer, toasts, rename_dialog, new_name;
    LnvCommand commands[CMD_COUNT];
    Tile *tiles;

    LnvStrBuf folder;        /* "": none is open */
    PhotoList photos;
    LnvFsWatchId watched;
    bool by_date;
    bool hearts_broken;      /* the file of the hearts is there but cannot be read: it is not written over */

    bool viewing;            /* one picture is open, the one with this key */
    uint64_t view_key;
    Picture view;
    uint64_t moved_key;      /* of the name that a rename, done or undone, has just given */
};

/* ==== Small things ============================================================================ */

static void set_flag(Photos *p, const char *path, bool on)
{
    const LnvValue v = lnv_value_bool(on);
    (void)lnv_store_set(p->store, path, &v);
}

static void set_text(Photos *p, const char *path, const char *format, ...) LNV_PRINTF_FORMAT(3, 4);
static void set_text(Photos *p, const char *path, const char *format, ...)
{
    LnvStrBuf text;
    LnvValue v;
    va_list args;
    lnv_strbuf_init(&text, NULL);
    va_start(args, format);
    (void)lnv_strbuf_appendfv(&text, format, args);
    va_end(args);
    v = lnv_value_string(lnv_strbuf_cstr(&text), text.len);
    (void)lnv_store_set(p->store, path, &v); /* copies it */
    lnv_strbuf_destroy(&text);
}

/* What went wrong, in the words of the user. What nobody can do anything about has the name of the result. */
static const char *why(LnvResult r)
{
    switch (r) {
    case LNV_ERR_ALREADY_EXISTS: return "已经有这个名字了";
    case LNV_ERR_NOT_FOUND: return "它已经不在了";
    case LNV_ERR_ACCESS_DENIED: return "没有权限";
    case LNV_ERR_BUSY: return "别的程序正在用它";
    case LNV_ERR_NO_SPACE: return "磁盘满了";
    case LNV_ERR_INVALID_ARGUMENT: return "这个名字不能用";
    default: return lnv_result_name(r);
    }
}

static void complain(Photos *p, const char *what, LnvResult r)
{
    LnvToastDesc td = lnv_toast_desc_default();
    td.severity = LNV_TOAST_ERROR;
    td.title_utf8 = what;
    td.message_utf8 = why(r);
    (void)lnv_toast_host_push(p->ui, p->toasts, &td, NULL);
}

/* "<folder>/<name>", good until the next call. Without memory "", which every function that gets it refuses. */
static const char *path_of(Photos *p, const char *name)
{
    lnv_strbuf_clear(&p->scratch);
    if (lnv_strbuf_append(&p->scratch, lnv_strbuf_view(&p->folder)) != LNV_OK) return "";
    return lnv_file_path_append(&p->scratch, lnv_str_from_cstr(name)) == LNV_OK ? lnv_strbuf_cstr(&p->scratch) : "";
}

static uint64_t key_of(const char *name) { return lnv_hash_bytes(name, strlen(name), 0u); }

/* The files of the program itself, as path_of: settings.json, and for each folder one with the hearts. */
static const char *private_path(Photos *p, bool hearts)
{
    const char *home = lnv_strbuf_cstr(&p->private_folder);
    lnv_strbuf_clear(&p->scratch);
    if (hearts) (void)lnv_strbuf_appendf(&p->scratch, "%s/hearts-%016llx.json", home, (unsigned long long)key_of(lnv_strbuf_cstr(&p->folder)));
    else (void)lnv_strbuf_appendf(&p->scratch, "%s/settings.json", home);
    return lnv_strbuf_cstr(&p->scratch);
}

static uint32_t index_of(const Photos *p, uint64_t key)
{
    uint32_t i;
    for (i = 0u; i < p->photos.count; ++i) {
        if (p->photos.items[i].key == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

/* The picture that the commands are about: the open one, or else the selected one. */
static uint32_t current_index(const Photos *p)
{
    uint32_t i = LNV_LIST_NO_INDEX;
    if (p->viewing) return index_of(p, p->view_key);
    return lnv_list_view_selected_indices(p->ui, p->list, &i, 1u) != 0u && i < p->photos.count ? i : LNV_LIST_NO_INDEX;
}

/* ==== The list of the folder ================================================================== */

static int compare_names(const void *a, const void *b)
{
    const uint32_t x = ((const Photo *)a)->rank, y = ((const Photo *)b)->rank;
    return (x > y) - (x < y);
}

static int compare_dates(const void *a, const void *b) /* the newest first */
{
    const int64_t x = ((const Photo *)a)->modified_ns, y = ((const Photo *)b)->modified_ns;
    return x != y ? (x < y) - (x > y) : compare_names(a, b);
}

/*
 * The window waits for this. A folder of some thousand pictures takes a few milliseconds; if yours can have a hundred thousand, or are on
 * the disc of another computer, do it in a job (lunivect/core/job.h) and hand the finished list over with lnv_ui_post.
 * After an error, too, the caller destroys out->arena.
 */
static LnvResult photo_list_read(PhotoList *out, const char *folder, const LnvCollator *collator, bool by_date)
{
    typedef struct Found {
        struct Found *next;
        Photo photo;
    } Found;
    Found *found = NULL, *f;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvStr *names;
    uint32_t *ranks, i = 0u;
    LnvResult r;

    memset(out, 0, sizeof(*out));
    lnv_arena_init(&out->arena, NULL, 0u, 0u);
    r = lnv_dir_open(NULL, folder, LNV_FS_FOLLOW_LINKS, &dir);
    while (r == LNV_OK && (r = lnv_dir_next(dir, &e)) == LNV_OK && e.name != NULL) {
        LnvFileInfo info = lnv_file_info_default();
        const char *mime = lnv_mime_from_name(lnv_str_make(e.name, e.name_len));
        if (e.name[0] == '.' || mime == NULL || strncmp(mime, "image/", 6u) != 0) continue;
        if (lnv_dir_entry_info(dir, &info) != LNV_OK || info.type == LNV_FILE_TYPE_FOLDER) continue; /* gone again, or "a.png" is a folder */
        f = (Found *)lnv_arena_alloc_zero(&out->arena, sizeof(*f), LNV_ALIGNOF(Found));
        if (f != NULL) f->photo.name = lnv_arena_strndup(&out->arena, e.name, e.name_len);
        if (f == NULL || f->photo.name == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            break;
        }
        f->photo.key = key_of(f->photo.name);
        f->photo.modified_ns = info.modified_ns;
        f->photo.bytes = info.byte_size;
        f->next = found;
        found = f;
        out->count++;
    }
    lnv_dir_close(dir);
    if (r != LNV_OK || out->count == 0u) return r;

    /* The names once in the order of the language: 阿 before 北, "2.jpg" before "10.jpg". After that only numbers are compared. */
    out->items = (Photo *)lnv_arena_alloc(&out->arena, sizeof(Photo) * (size_t)out->count, LNV_ALIGNOF(Photo));
    names = (LnvStr *)lnv_arena_alloc(&out->arena, sizeof(LnvStr) * (size_t)out->count, LNV_ALIGNOF(LnvStr));
    ranks = (uint32_t *)lnv_arena_alloc(&out->arena, sizeof(uint32_t) * (size_t)out->count, LNV_ALIGNOF(uint32_t));
    if (out->items == NULL || names == NULL || ranks == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (f = found; f != NULL; f = f->next, ++i) {
        out->items[i] = f->photo;
        names[i] = lnv_str_from_cstr(f->photo.name);
    }
    r = lnv_collator_sort(collator, names, out->count, NULL, ranks);
    if (r != LNV_OK) return r;
    for (i = 0u; i < out->count; ++i) out->items[i].rank = ranks[i];
    qsort(out->items, out->count, sizeof(Photo), by_date ? compare_dates : compare_names);
    return LNV_OK;
}

static uint32_t model_count(const LnvListModel *m) { return ((const Photos *)(const void *)m)->photos.count; }
static uint64_t model_key(const LnvListModel *m, uint32_t i) { return ((const Photos *)(const void *)m)->photos.items[i].key; }
static uint32_t model_index(const LnvListModel *m, uint64_t key) { return index_of((const Photos *)(const void *)m, key); }

static LnvResult model_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    Photos *p = (Photos *)(void *)m; /* there is one list view, so one place for it is enough */
    p->changed = fn;
    p->changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void model_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((Photos *)(void *)m)->changed = NULL;
}

static const LnvListModelVtbl model_vtbl = {(uint32_t)sizeof(LnvListModelVtbl), model_count, model_key, NULL, model_index,
                                            model_subscribe, model_unsubscribe};

/* ==== Pictures ================================================================================ */

static void picture_forget(Photos *p, Picture *pic)
{
    const LnvRender2DImage none = {0};
    const LnvValue v = lnv_value_image(none);
    if (pic->request != 0u) lnv_image_provider_cancel(p->provider, pic->request);
    pic->request = 0u;
    if (pic->image.id == 0u) return;
    (void)lnv_node_set(p->ui, pic->node, LNV_PROP_SOURCE, &v); /* first out of the node, then gone */
    lnv_render2d_image_destroy(p->render2d, pic->image);
    pic->image = none;
}

/* The answer to a request. Every READY one is released; `pic` is NULL if nobody wants it any more. */
static void picture_arrived(Photos *p, Picture *pic, const LnvImageReadyView *ready)
{
    LnvRender2DImageDesc id = lnv_render2d_image_desc_default();
    if (pic != NULL) pic->request = 0u;
    if (ready->status != LNV_IMAGE_STATUS_READY) return; /* not a picture after all: the tile keeps its name */
    id.width = ready->width;
    id.height = ready->height;
    id.pixels = ready->rgba_pixels;
    if (pic != NULL && lnv_render2d_image_create(p->render2d, &id, &pic->image) == LNV_OK) {
        const LnvValue v = lnv_value_image(pic->image);
        (void)lnv_node_set(p->ui, pic->node, LNV_PROP_SOURCE, &v);
    }
    lnv_image_provider_release(p->provider, ready->req_id);
}

/* What lnv_image_fetch_file makes a path of again: "file:///" and the path, in which '%', '#' and the like are written as %XX. Good until
 * the next call; without memory "", which the provider refuses. */
static const char *address_of(Photos *p, const char *name)
{
    const LnvStr path = lnv_str_from_cstr(path_of(p, name));
    lnv_strbuf_clear(&p->address);
    if (lnv_strbuf_append_cstr(&p->address, "file:///") != LNV_OK) return "";
    return lnv_url_append_encoded(&p->address, path, LNV_URL_KEEP_SLASH) == LNV_OK ? lnv_strbuf_cstr(&p->address) : "";
}

/* `pixels` 0: as large as it is, at most 2048. Otherwise a square of that size from its middle. */
static void picture_ask(Photos *p, Picture *pic, const char *name, uint32_t pixels)
{
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageReadyView now = lnv_image_ready_view_init();
    picture_forget(p, pic);
    if (p->render2d == NULL) return;
    rd.uri = address_of(p, name);
    rd.target_width = rd.target_height = pixels;
    rd.fit_mode = pixels != 0u ? 1u : 0u;
    rd.priority = pixels != 0u ? LNV_IMAGE_PRIORITY_NORMAL : LNV_IMAGE_PRIORITY_HIGH;
    if (lnv_image_provider_request(p->provider, &rd, &pic->request, &now) != LNV_OK) pic->request = 0u;
    else if (now.status != LNV_IMAGE_STATUS_PENDING) picture_arrived(p, pic, &now); /* it was still in the cache */
}

static void pictures_take(Photos *p)
{
    LnvImageReadyView ready = lnv_image_ready_view_init();
    while (lnv_image_provider_poll_ready(p->provider, &ready)) {
        Picture *pic = p->view.request == ready.req_id ? &p->view : NULL;
        Tile *t;
        for (t = p->tiles; t != NULL && pic == NULL; t = t->next) {
            if (t->picture.request == ready.req_id) pic = &t->picture;
        }
        picture_arrived(p, pic, &ready);
    }
}

/* ==== Tiles =================================================================================== */

static LnvResult tile_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    static const LnvWidgetClassId widgets[3] = {LNV_WIDGET_IMAGE, LNV_WIDGET_TEXT, LNV_WIDGET_TEXT};
    Photos *p = (Photos *)user;
    Tile *t = (Tile *)lnv_arena_alloc_zero(&p->keep, sizeof(*t), LNV_ALIGNOF(Tile));
    LnvNode column, child[3];
    uint32_t i;
    LnvResult r;
    LNV_UNUSED(view_type);
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &column);
    if (r != LNV_OK) return r;
    for (i = 0u; i < 3u && r == LNV_OK; ++i) {
        r = lnv_node_create(ui, widgets[i], &child[i]);
        if (r == LNV_OK) r = lnv_node_append(ui, column, child[i]);
        if (r == LNV_OK) r = lnv_node_set_length(ui, child[i], LNV_PROP_WIDTH, lnv_length_fill(1.0f));
    }
    if (r != LNV_OK) {
        lnv_node_destroy(ui, column); /* and the children that it has */
        return r;
    }
    t->picture.node = child[0];
    t->name = child[1];
    t->date = child[2];
    (void)lnv_node_set_float(ui, column, LNV_PROP_GAP, 4.0f);
    (void)lnv_node_set_length(ui, t->picture.node, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    (void)lnv_node_set_enum(ui, t->picture.node, LNV_PROP_FIT, LNV_PROP_FIT_COVER);
    (void)lnv_node_set_enum(ui, t->name, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE);
    (void)lnv_node_set_float(ui, t->date, LNV_PROP_FONT_SIZE, 12.0f);
    (void)lnv_node_set_float(ui, t->date, LNV_PROP_OPACITY, 0.7f);
    lnv_node_set_user(ui, column, t);
    t->next = p->tiles;
    p->tiles = t;
    *out_node = column;
    return LNV_OK;
}

/* In the time zone of this computer. lnv_platform_date_style has the patterns that the user is used to, if you want those. */
static void format_date(int64_t ns, const char *pattern, char *buf, size_t cap)
{
    LnvDateTime at;
    buf[0] = '\0';
    if (lnv_date_time_from_unix_ns(ns, &at) == LNV_OK) (void)lnv_date_time_format(at, pattern, NULL, buf, cap, NULL);
}

static void tile_bind(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t index, void *user)
{
    Photos *p = (Photos *)user;
    Tile *t = (Tile *)lnv_node_user(ui, node);
    const Photo *photo = &p->photos.items[index];
    char date[64];
    LNV_UNUSED(model);
    format_date(photo->modified_ns, "yyyy-MM-dd", date, sizeof(date));
    (void)lnv_node_set_string(ui, t->name, LNV_PROP_TEXT, photo->name);
    (void)lnv_node_set_string(ui, t->date, LNV_PROP_TEXT, date);
    picture_ask(p, &t->picture, photo->name, 320u);
}

/* The tile has left the window: what it has asked for is not needed any more, and its memory goes to the next ones. */
static void tile_unbind(LnvUi *ui, LnvNode node, void *user) { picture_forget((Photos *)user, &((Tile *)lnv_node_user(ui, node))->picture); }

/* ==== Hearts: for each folder the names of the pictures that somebody likes, in a file of JSON: ["a.jpg", "b.jpg"] ==== */

static void hearts_load(Photos *p)
{
    const LnvAllocator *a = lnv_default_allocator();
    LnvJsonDoc *doc = NULL;
    void *text = NULL;
    size_t size = 0u;
    uint32_t i;
    LnvResult r = lnv_fs_read_all(lnv_native_file_system(), private_path(p, true), a, 4u * 1024u * 1024u, &text, &size);
    if (r == LNV_OK) r = lnv_json_parse(a, (const char *)text, size, NULL, &doc, NULL);
    for (i = 0u; i < lnv_json_count(lnv_json_root(doc)); ++i) {
        const char *name; /* somebody can have changed the file: what is not a text, or not a picture of this folder, is left out */
        uint32_t at = LNV_LIST_NO_INDEX;
        if (lnv_json_get_cstr(lnv_json_at(lnv_json_root(doc), i), &name) == LNV_OK) at = index_of(p, key_of(name));
        if (at != LNV_LIST_NO_INDEX) p->photos.items[at].heart = true;
    }
    p->hearts_broken = r != LNV_OK && r != LNV_ERR_NOT_FOUND; /* NOT_FOUND: nobody has liked anything yet */
    lnv_json_doc_destroy(doc);
    if (text != NULL) lnv_free(a, text, size + 1u, 1u); /* with the NUL behind it */
}

static LnvResult hearts_save(Photos *p)
{
    LnvStrBuf text;
    LnvJsonWriter w;
    uint32_t i;
    LnvResult r;
    if (p->hearts_broken) return LNV_ERR_INVALID_DATA;
    lnv_strbuf_init(&text, NULL);
    (void)lnv_json_writer_init(&w, &text, 2u); /* the writer keeps the first error, and lnv_json_writer_finish tells it */
    (void)lnv_json_begin_array(&w);
    for (i = 0u; i < p->photos.count; ++i) {
        if (p->photos.items[i].heart) (void)lnv_json_write_string(&w, p->photos.items[i].name);
    }
    (void)lnv_json_end_array(&w);
    r = lnv_json_writer_finish(&w);
    if (r == LNV_OK) r = lnv_fs_write_all(private_path(p, true), text.data, text.len, LNV_FS_REPLACE); /* all of it or nothing */
    lnv_strbuf_destroy(&text);
    return r;
}

/* ==== What the window shows =================================================================== */

static void view_text(Photos *p, uint32_t index)
{
    const Photo *photo = &p->photos.items[index];
    char date[64];
    format_date(photo->modified_ns, "yyyy-MM-dd HH:mm", date, sizeof(date));
    set_text(p, "view.name", "%s", photo->name);
    set_text(p, "view.info", "%u / %u · %llu KB · %s", index + 1u, p->photos.count, (unsigned long long)((photo->bytes + 1023u) / 1024u), date);
    set_flag(p, "view.heart", photo->heart);
}

/* A command that cannot do anything now is off, and so is its button. */
static void commands_update(Photos *p)
{
    const uint32_t at = current_index(p);
    const bool any = at != LNV_LIST_NO_INDEX;
    LnvUndoStateSnapshot undo;
    memset(&undo, 0, sizeof(undo));
    undo.size = (uint32_t)sizeof(undo);
    (void)lnv_undo_stack_state(p->undo, &undo);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_UNDO], undo.can_undo);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_REDO], undo.can_redo);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_RENAME], any);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_TRASH], any);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_PREVIOUS], p->viewing && any && at > 0u);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_NEXT], p->viewing && any && at + 1u < p->photos.count);
    lnv_ui_command_set_enabled(p->ui, p->commands[CMD_CLOSE], p->viewing);
}

static void select_index(Photos *p, uint32_t index)
{
    (void)lnv_list_view_set_selection(p->ui, p->list, &index, 1u);
    (void)lnv_list_view_scroll_to_index(p->ui, p->list, index, LNV_LIST_SCROLL_NEAREST, false);
}

/* Directly in the nodes: a value of the store reaches them only in the next lnv_ui_update, and until then the focus cannot go there. */
static void view_show(Photos *p, bool on)
{
    p->viewing = on;
    (void)lnv_node_set_enum(p->ui, p->viewer, LNV_PROP_VISIBILITY, on ? LNV_PROP_VISIBILITY_VISIBLE : LNV_PROP_VISIBILITY_COLLAPSED);
    (void)lnv_node_set_bool(p->ui, p->browser, LNV_PROP_ENABLED, !on); /* nothing behind the picture takes the focus */
    (void)lnv_node_focus(p->ui, on ? p->viewer : p->list, LNV_FOCUS_PROGRAM);
}

static void view_open(Photos *p, uint32_t index)
{
    if (!p->viewing) view_show(p, true);
    p->view_key = p->photos.items[index].key;
    view_text(p, index);
    picture_ask(p, &p->view, p->photos.items[index].name, 0u);
    select_index(p, index); /* so that the list is at this picture afterwards */
    commands_update(p);
}

static void view_close(Photos *p)
{
    view_show(p, false);
    picture_forget(p, &p->view);
    commands_update(p);
}

/* `p->photos` is another list now. `key` is what to select; 0: what was selected stays selected, the list view finds it by its key. */
static void photos_show(Photos *p, uint64_t key)
{
    const LnvListChange all = {LNV_LIST_CHANGE_RESET, 0u, 0u, 0u};
    const uint32_t at = index_of(p, key);
    if (p->changed != NULL) p->changed(p->changed_user, &all);
    if (at != LNV_LIST_NO_INDEX) {
        select_index(p, at);
        p->view_key = key;
    }
    if (p->viewing && current_index(p) == LNV_LIST_NO_INDEX) view_close(p);
    if (p->viewing) view_text(p, current_index(p));
    set_text(p, "ui.count", "%u 张", p->photos.count);
    set_text(p, "ui.folder", "%s", lnv_strbuf_cstr(&p->folder));
    set_text(p, "ui.empty", "%s", p->photos.count != 0u ? "" : p->folder.len != 0u ? "这个文件夹里没有图片" : "选一个有图片的文件夹");
    commands_update(p);
}

static void photos_reload(Photos *p, uint64_t key)
{
    PhotoList fresh;
    LnvResult r;
    if (p->folder.len == 0u) return;
    r = photo_list_read(&fresh, lnv_strbuf_cstr(&p->folder), p->collator, p->by_date);
    if (r != LNV_OK) { /* the folder is gone: show that there is nothing */
        lnv_arena_destroy(&fresh.arena);
        memset(&fresh, 0, sizeof(fresh));
        complain(p, "读不了这个文件夹", r);
    }
    lnv_arena_destroy(&p->photos.arena);
    p->photos = fresh;
    hearts_load(p);
    photos_show(p, key);
}

/* ==== Woken from another thread =============================================================== */

static void changes_take(Photos *p)
{
    LnvFsWatchEvent events[32];
    uint32_t count = 0u, i;
    bool any = false;
    while (lnv_fs_watch_poll(p->watch, events, LNV_ARRAY_COUNT(events), &count, NULL) == LNV_OK && count > 0u) {
        for (i = 0u; i < count; ++i) {
            /* Perhaps another picture under the same name: not the one of the cache. */
            if (events[i].path != NULL) lnv_image_provider_invalidate(p->provider, address_of(p, events[i].path));
            any = true;
        }
    }
    if (any) photos_reload(p, 0u); /* whatever it was: the folder is listed again, and nothing can be missed */
}

static void photos_woken(LnvUi *ui, void *user)
{
    Photos *p = (Photos *)user;
    LNV_UNUSED(ui);
    lnv_atomic_store_u32(&p->woken, 0u, LNV_ORDER_RELEASE); /* before looking: what comes from now on wakes again */
    pictures_take(p);
    changes_take(p);
}

static void photos_wake(void *user) /* on any thread */
{
    Photos *p = (Photos *)user;
    if (lnv_atomic_exchange_u32(&p->woken, 1u, LNV_ORDER_ACQ_REL) != 0u) return;
    if (lnv_ui_post(p->ui, photos_woken, p) != LNV_OK) lnv_atomic_store_u32(&p->woken, 0u, LNV_ORDER_RELEASE);
}

/* ==== Another name, and back ================================================================== */

typedef struct Rename {
    Photos *p;
    const char *from, *to;
} Rename;

static LnvResult rename_file(Photos *p, const char *from, const char *to)
{
    const char *name = lnv_file_path_name(lnv_str_from_cstr(to)).ptr;
    const uint32_t at = index_of(p, key_of(lnv_file_path_name(lnv_str_from_cstr(from)).ptr));
    const LnvResult r = lnv_fs_rename(from, to, 0u); /* without LNV_FS_REPLACE another file with that name is safe */
    if (r != LNV_OK) return r;
    p->moved_key = key_of(name);
    if (at == LNV_LIST_NO_INDEX || !p->photos.items[at].heart) return LNV_OK;
    p->photos.items[at].name = name; /* the heart goes with it */
    (void)hearts_save(p);
    return LNV_OK;
}

static LnvResult rename_redo(void *cmd) { return rename_file(((Rename *)cmd)->p, ((Rename *)cmd)->from, ((Rename *)cmd)->to); }
static LnvResult rename_undo(void *cmd) { return rename_file(((Rename *)cmd)->p, ((Rename *)cmd)->to, ((Rename *)cmd)->from); }
/* The commands are in p->keep, so there is no `destroy` that gives their memory back. */
static const LnvUndoCommandVtbl rename_vtbl = {(uint32_t)sizeof(LnvUndoCommandVtbl), rename_redo, rename_undo, NULL, NULL};

/* Does it and remembers it. After an error nothing has happened. The ending stays as it is: a picture stays a picture. */
static LnvResult photos_rename(Photos *p, uint32_t index, LnvStr stem)
{
    LnvUndoCommandDesc cd = lnv_undo_command_desc_default();
    const char *old_name = p->photos.items[index].name, *path = path_of(p, old_name), *dot = strrchr(old_name, '.');
    Rename *m = (Rename *)lnv_arena_alloc_zero(&p->keep, sizeof(*m), LNV_ALIGNOF(Rename));
    LnvStrBuf name;
    LnvResult r;
    if (m == NULL || (m->from = lnv_arena_strndup(&p->keep, path, strlen(path))) == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_strbuf_init(&name, NULL);
    r = lnv_strbuf_append(&name, stem);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&name, dot);
    /* "a/b" would be a file in another folder. */
    if (r == LNV_OK && (stem.len == 0u || lnv_file_path_name(lnv_strbuf_view(&name)).len != name.len)) r = LNV_ERR_INVALID_ARGUMENT;
    path = path_of(p, lnv_strbuf_cstr(&name));
    if (r == LNV_OK && (m->to = lnv_arena_strndup(&p->keep, path, strlen(path))) == NULL) r = LNV_ERR_OUT_OF_MEMORY;
    m->p = p;
    cd.vtbl = &rename_vtbl;
    cd.cmd_user = m;
    cd.label_utf8 = "改名";
    if (r == LNV_OK) r = lnv_undo_stack_push(p->undo, &cd); /* calls rename_redo, and keeps the command only if that went well */
    lnv_strbuf_destroy(&name);
    return r;
}

static void on_rename_done(LnvUi *ui, LnvUiEvent *e, void *user)
{
    Photos *p = (Photos *)user;
    const uint32_t at = current_index(p);
    LnvValue text;
    LnvResult r = lnv_node_get(ui, p->new_name, LNV_PROP_TEXT, &text);
    LNV_UNUSED(e);
    if (at == LNV_LIST_NO_INDEX) r = LNV_ERR_NOT_FOUND; /* another program has taken the file away in the meantime */
    if (r == LNV_OK) r = photos_rename(p, at, lnv_str_make(text.u.str.ptr, text.u.str.len));
    if (r != LNV_OK) {
        set_text(p, "rename.error", "%s", why(r)); /* the question stays open, for another name */
        (void)lnv_node_focus(ui, p->new_name, LNV_FOCUS_PROGRAM);
        return;
    }
    lnv_dialog_close(ui, p->rename_dialog, LNV_DIALOG_RESULT_ACCEPT);
    photos_reload(p, p->moved_key);
}

static void rename_ask(Photos *p, uint32_t index)
{
    const LnvStr stem = lnv_file_path_stem(lnv_str_from_cstr(p->photos.items[index].name));
    const LnvTextRange all = {0u, (uint32_t)stem.len};
    (void)lnv_node_set_string_n(p->ui, p->new_name, LNV_PROP_TEXT, stem.ptr, stem.len);
    set_text(p, "rename.error", "%s", "");
    (void)lnv_dialog_open(p->ui, p->rename_dialog, lnv_ui_root(p->ui));
    (void)lnv_text_field_set_selection(p->ui, p->new_name, all); /* typing replaces it */
}

/* ==== Commands and events ===================================================================== */

static void photos_trash(Photos *p, uint32_t index)
{
    const LnvResult r = p->host.trash(path_of(p, p->photos.items[index].name));
    const uint32_t next = index + 1u < p->photos.count ? index + 1u : index > 0u ? index - 1u : index; /* takes its place */
    const uint64_t key = p->photos.items[next].key;
    const bool viewing = p->viewing;
    if (r != LNV_OK) {
        complain(p, "没有删掉", r);
        return;
    }
    photos_reload(p, key);
    if (viewing && index_of(p, key) != LNV_LIST_NO_INDEX) view_open(p, index_of(p, key));
}

static void on_command(LnvUi *ui, LnvCommand command, void *user) /* those that are off do not come here */
{
    Photos *p = (Photos *)user;
    const uint32_t at = current_index(p);
    uint32_t c = 0u;
    LnvResult r;
    LNV_UNUSED(ui);
    while (c < CMD_COUNT && p->commands[c].id != command.id) ++c;
    switch (c) {
    case CMD_OPEN: p->host.choose_folder(p->host.user); break;
    case CMD_UNDO:
    case CMD_REDO:
        r = c == CMD_UNDO ? lnv_undo_stack_undo(p->undo) : lnv_undo_stack_redo(p->undo);
        if (r == LNV_OK) photos_reload(p, p->moved_key);
        else complain(p, c == CMD_UNDO ? "撤销不了" : "重做不了", r);
        break;
    case CMD_RENAME: rename_ask(p, at); break;
    case CMD_TRASH: photos_trash(p, at); break;
    case CMD_PREVIOUS: view_open(p, at - 1u); break;
    case CMD_NEXT: view_open(p, at + 1u); break;
    default: view_close(p); break;
    }
}

static void on_open_photo(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    view_open((Photos *)user, ((const LnvListItemEventArgs *)e->args)->index);
}

static void on_select(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    commands_update((Photos *)user);
}

static void on_heart(LnvUi *ui, LnvUiEvent *e, void *user)
{
    Photos *p = (Photos *)user;
    const uint32_t at = current_index(p);
    LnvResult r;
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    p->photos.items[at].heart = !p->photos.items[at].heart;
    r = hearts_save(p);
    if (r != LNV_OK) complain(p, "喜欢没有记下来", r);
    view_text(p, at);
}

static bool is_checked(LnvUi *ui, const LnvUiEvent *e)
{
    LnvValue v;
    return lnv_node_get(ui, e->current, LNV_PROP_CHECKED, &v) == LNV_OK && v.u.b;
}

static void on_by_date(LnvUi *ui, LnvUiEvent *e, void *user)
{
    Photos *p = (Photos *)user;
    p->by_date = is_checked(ui, e);
    (void)lnv_settings_set_bool(p->settings, LNV_SETTINGS_LAYER_USER, "byDate", p->by_date);
    photos_reload(p, 0u);
}

static void on_hotkey(LnvUi *ui, LnvUiEvent *e, void *user)
{
    Photos *p = (Photos *)user;
    const bool on = is_checked(ui, e);
    const LnvResult r = p->host.set_hotkey(p->host.user, on);
    if (r != LNV_OK) {
        complain(p, "这个热键用不了", r);
        set_flag(p, "ui.hotkey", false); /* and the box with it */
    }
    (void)lnv_settings_set_bool(p->settings, LNV_SETTINGS_LAYER_USER, "hotkey", on && r == LNV_OK);
}

/* ==== Opening a folder, beginning and end ===================================================== */

LnvResult photos_open_folder(Photos *p, const char *path)
{
    LnvFsWatchId watched = 0u;
    LnvStrBuf folder;
    PhotoList photos;
    LnvResult r;
    memset(&photos, 0, sizeof(photos));
    lnv_strbuf_init(&folder, NULL);
    r = lnv_file_path_normalize(lnv_str_from_cstr(path), &folder); /* '/' on every system, and one way to write each folder */
    /* First the watch, then the list: the other way round what happens in between would be missed. Some folders cannot be watched, such as
     * those of other computers, and the one that is open already is; neither is a reason not to show it. */
    if (r == LNV_OK) (void)lnv_fs_watch_add(p->watch, lnv_strbuf_cstr(&folder), 0u, &watched);
    if (r == LNV_OK) r = photo_list_read(&photos, lnv_strbuf_cstr(&folder), p->collator, p->by_date);
    if (r != LNV_OK) { /* the old folder stays open */
        lnv_arena_destroy(&photos.arena);
        lnv_fs_watch_remove(p->watch, watched);
        lnv_strbuf_destroy(&folder);
        return r;
    }
    if (p->viewing) view_close(p);
    lnv_arena_destroy(&p->photos.arena);
    p->photos = photos;
    if (watched != 0u || !lnv_str_eq(lnv_strbuf_view(&folder), lnv_strbuf_view(&p->folder))) {
        lnv_fs_watch_remove(p->watch, p->watched);
        p->watched = watched;
    }
    lnv_strbuf_destroy(&p->folder);
    p->folder = folder;
    (void)lnv_undo_stack_clear(p->undo); /* it was about files that are not in the window any more */
    (void)lnv_settings_set_string(p->settings, LNV_SETTINGS_LAYER_USER, "folder", lnv_strbuf_cstr(&p->folder));
    hearts_load(p);
    photos_show(p, 0u);
    return LNV_OK;
}

static LnvResult load_layout(Photos *p, LnvNode parent)
{
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiag d;
    uint32_t i;
    LnvResult r = lnv_layout_load_text(p->ctx, (const char *)window_layout, sizeof(window_layout), NULL, &doc, &diags);
    for (i = 0u; i < lnv_layout_diag_count(diags); ++i) {
        if (lnv_layout_diag_get(diags, i, &d) == LNV_OK) LNV_LOG_ERRORF(p->ctx, "photo-folder", "layout:%u:%u: %s: %s", d.line, d.column, d.code, d.message);
    }
    lnv_layout_diag_list_destroy(diags);
    id.parent = parent;
    id.model = lnv_store_model(p->store);
    if (r == LNV_OK) r = lnv_layout_instantiate(p->ui, doc, &id, &p->window);
    lnv_layout_doc_release(doc); /* the instance has its own reference */
    return r;
}

/* The layout looks for these by their names, so they have to be there first. */
static LnvResult register_names(Photos *p, LnvNode scope)
{
    static const struct { const char *name; LnvUiHandlerFn fn; } handlers[] = {
        {"onOpenPhoto", on_open_photo}, {"onSelect", on_select}, {"onByDate", on_by_date}, {"onHotkey", on_hotkey},
        {"onHeart", on_heart}, {"onRenameDone", on_rename_done}};
    static const struct { const char *name, *label; LnvShortcut shortcut; } commands[CMD_COUNT] = {
        {"photos.open", "打开文件夹", {'o', LNV_MOD_PRIMARY}}, {"photos.undo", "撤销", {'z', LNV_MOD_PRIMARY}},
        {"photos.redo", "重做", {'z', LNV_MOD_PRIMARY | LNV_MOD_SHIFT}}, {"photos.rename", "改名", {LNV_KEY_F2, 0u}},
        {"photos.trash", "删到回收站", {LNV_KEY_DELETE, 0u}}, {"view.previous", "上一张", {LNV_KEY_LEFT, 0u}},
        {"view.next", "下一张", {LNV_KEY_RIGHT, 0u}}, {"view.close", "关闭", {LNV_KEY_ESCAPE, 0u}}};
    LnvResult r = LNV_OK;
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(handlers) && r == LNV_OK; ++i) r = lnv_ui_register_handler(p->ui, handlers[i].name, handlers[i].fn, p);
    for (i = 0u; i < CMD_COUNT && r == LNV_OK; ++i) {
        LnvCommandDesc cd = lnv_command_desc_default();
        cd.name = commands[i].name;
        cd.label = commands[i].label;
        cd.shortcut = commands[i].shortcut;
        cd.scope = scope; /* not in the dialog: Delete in its text field deletes a letter, not a file */
        cd.execute = on_command;
        cd.user = p;
        r = lnv_ui_command_create(p->ui, &cd, &p->commands[i]);
    }
    return r;
}

/* A Panel with the layout in it: the commands work as long as the focus is somewhere in the Panel. */
static LnvResult build_window(Photos *p)
{
    static const char *const texts[] = {"view.name", "view.info", "rename.error"};
    LnvListViewDelegate tiles = lnv_list_view_delegate_default();
    LnvNode scope = {0};
    uint32_t i;
    LnvResult r = lnv_ui_register_builtin_widgets(p->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO);
    if (r == LNV_OK) r = lnv_node_create(p->ui, LNV_WIDGET_PANEL, &scope);
    if (r == LNV_OK) r = lnv_node_append(p->ui, lnv_ui_root(p->ui), scope);
    if (r == LNV_OK) r = lnv_node_set_length(p->ui, scope, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
    if (r == LNV_OK) r = lnv_node_set_length(p->ui, scope, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    if (r == LNV_OK) r = register_names(p, scope);
    if (r != LNV_OK) return r;
    set_flag(p, "ui.byDate", p->by_date); /* what the layout asks for has a value before it does */
    set_flag(p, "ui.hotkey", false);
    set_flag(p, "view.heart", false);
    for (i = 0u; i < LNV_ARRAY_COUNT(texts); ++i) set_text(p, texts[i], "%s", "");
    photos_show(p, 0u);
    r = load_layout(p, scope);
    if (r != LNV_OK) return r;
    p->rename_dialog = lnv_ui_find(p->ui, scope, "renameDialog");
    p->new_name = lnv_ui_find(p->ui, scope, "newName");
    p->browser = lnv_ui_find(p->ui, scope, "browser");
    p->list = lnv_ui_find(p->ui, scope, "photos");
    p->viewer = lnv_ui_find(p->ui, scope, "viewer");
    p->toasts = lnv_ui_find(p->ui, scope, "toasts");
    p->view.node = lnv_ui_find(p->ui, scope, "picture");
    tiles.create_item = tile_create;
    tiles.bind_item = tile_bind;
    tiles.unbind_item = tile_unbind;
    tiles.user = p;
    r = lnv_node_detach(p->ui, p->rename_dialog); /* lnv_dialog_open puts it over the window, and wants it alone */
    if (r == LNV_OK) r = lnv_list_view_set_delegate(p->ui, p->list, &tiles);
    return r == LNV_OK ? lnv_list_view_set_model(p->ui, p->list, &p->model) : r;
}

LnvResult photos_create(LnvContext *ctx, LnvUi *ui, LnvRender2D *render2d, const PhotosHost *host, const char *private_folder,
                        Photos **out_photos)
{
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvFsWatchDesc wd = lnv_fs_watch_desc_default();
    LnvCollatorDesc cd = lnv_collator_desc_default();
    bool hotkey = false;
    LnvResult r;
    Photos *p = (Photos *)lnv_alloc(lnv_default_allocator(), sizeof(*p), LNV_ALIGNOF(Photos));
    *out_photos = NULL;
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(p, 0, sizeof(*p)); /* so that photos_destroy can take away whatever is there */
    p->model.vtbl = &model_vtbl;
    p->ctx = ctx;
    p->ui = ui;
    p->render2d = render2d;
    p->host = *host;
    lnv_arena_init(&p->keep, NULL, 0u, 0u);
    lnv_strbuf_init(&p->scratch, NULL);
    lnv_strbuf_init(&p->address, NULL);
    lnv_strbuf_init(&p->folder, NULL);
    lnv_strbuf_init(&p->private_folder, NULL);

    r = lnv_strbuf_append_cstr(&p->private_folder, private_folder);
    if (r == LNV_OK) r = lnv_fs_make_dir(private_folder, LNV_FS_PARENTS | LNV_FS_PRIVATE);
    if (r == LNV_OK) r = lnv_settings_create(ctx, NULL, &p->settings);
    if (r == LNV_OK) { /* a file that cannot be read is put aside by lnv_settings_load_file: then the settings are as new */
        (void)lnv_settings_load_file(p->settings, LNV_SETTINGS_LAYER_USER, private_path(p, false), NULL);
        (void)lnv_settings_get_bool(p->settings, "byDate", &p->by_date);
        (void)lnv_settings_get_bool(p->settings, "hotkey", &hotkey);
        r = lnv_undo_stack_create(ctx, NULL, &p->undo);
    }
    cd.language = "zh-CN"; /* that of the texts of this program */
    if (r == LNV_OK) r = lnv_collator_create(&cd, &p->collator);
    wd.wake_fn = photos_wake;
    wd.wake_user = p;
    if (r == LNV_OK) r = lnv_fs_watch_create(ctx, &wd, &p->watch);
    pd.on_ready = photos_wake;
    pd.on_ready_user = p;
    pd.output_alpha = LNV_IMAGE_ALPHA_STRAIGHT; /* what lnv_render2d_image_create wants; the default is the other */
    pd.max_source_bytes = 64u * 1024u * 1024u;  /* photographs; the defaults are for icons and covers */
    pd.max_decode_bytes = (size_t)512u * 1024u * 1024u;
    if (r == LNV_OK) r = lnv_image_provider_create(ctx, &pd, &p->provider);
    sd.scheme = "file";
    sd.fetch = lnv_image_fetch_file;
    sd.user = (void *)(uintptr_t)lnv_native_file_system(); /* whole paths. For the files of a program better lnv_dir_file_system_create */
    if (r == LNV_OK) r = lnv_image_provider_register_scheme(p->provider, &sd);
    if (r == LNV_OK) r = lnv_store_create(ctx, NULL, &p->store);
    if (r == LNV_OK) r = build_window(p);
    if (r != LNV_OK) {
        photos_destroy(p);
        return r;
    }
    if (hotkey) set_flag(p, "ui.hotkey", host->set_hotkey(host->user, true) == LNV_OK); /* only because the user has once asked for it */
    *out_photos = p;
    return LNV_OK;
}

LnvSettings *photos_settings(Photos *p) { return p->settings; }

void photos_destroy(Photos *p)
{
    if (p == NULL) return;
    if (p->settings != NULL) (void)lnv_settings_save_file(p->settings, LNV_SETTINGS_LAYER_USER, private_path(p, false));
    if (p->view.node.id != 0u) picture_forget(p, &p->view);
    lnv_layout_instance_destroy(p->window); /* the list view lets go of every tile, and the tiles of their pictures */
    lnv_image_provider_destroy(p->provider); /* after this and the next line no other thread calls photos_wake */
    lnv_fs_watch_destroy(p->watch);
    lnv_store_destroy(p->store);
    lnv_collator_destroy(p->collator);
    lnv_undo_stack_destroy(p->undo);
    lnv_settings_destroy(p->settings);
    lnv_arena_destroy(&p->photos.arena);
    lnv_arena_destroy(&p->keep);
    lnv_strbuf_destroy(&p->scratch);
    lnv_strbuf_destroy(&p->address);
    lnv_strbuf_destroy(&p->folder);
    lnv_strbuf_destroy(&p->private_folder);
    lnv_free(lnv_default_allocator(), p, sizeof(*p), LNV_ALIGNOF(Photos));
}
