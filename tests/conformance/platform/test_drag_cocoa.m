/*
 * Lunivect Platform - tests: drags between a window of ours and another program on a Mac, and a clipboard whose content is made later
 * (RFC-0040 sections 6 and 7).
 * SPDX-License-Identifier: MIT
 *
 * The other program is tests/platform/mac_other.m. They move the mouse and change the clipboard, so they only run with LNV_TEST_MOUSE=1:
 * on a machine without a person.
 */
#include "lnv_test.h"

#include "lunivect/core/files.h"
#include "lunivect/core/time.h"
#include "lunivect/core/transfer.h"
#include "lunivect/platform.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../platform/mac_other.h"
#include "../../platform/mac_screen.h"

#define LNV_ERR_UNKNOWN_YET LNV_ERR_WRONG_THREAD          /* nothing here returns it */
#define LNV_CHECK_EQ_STR(a, b) same_text(__LINE__, (a), (b))

static void same_text(int line, const char *got, const char *want)
{
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "\"%s\" instead of \"%s\"", got, want);
}

/* ==== Ours ========================================================================================================= */

typedef struct DragFx {
    LnvContext *ctx;
    LnvPlatform *p;
    LnvPlatformWindow *w;
    NSWindow *ns;
    Other other;
    bool gives;                        /* the other program */
    bool writes_early;                 /* the application, a file that it shall make later */
    bool slow;                         /* to name the files: the button is released by then */
    MacPath path;
    pthread_t hand;
    /* What comes in. */
    uint32_t over, leave, drop, old_events, calls_in_wait;
    LnvDragAction answer, allowed, allowed_first;
    LnvResult result;
    char types[512], type[130], text[256];
    uint32_t files, skipped;
    char file[512];
    void *session;
    float x, y;
    LnvKeyMods mods;
    /* What goes out. */
    LnvDragDesc drag;
    bool want_drag;
    LnvResult started;
    LnvDragOutEventData end;
    uint32_t ends, frames, cancels, escs;
    bool give_up_at_once, give_up_soon;
    uint64_t drag_id;
    uint32_t give_up_after;            /* frames */
    int64_t last_frame_ns, longest_ns;
} DragFx;

static void dfx_drop(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    DragFx *f = (DragFx *)user;
    uint32_t i;
    f->calls_in_wait += 1u;
    f->session = in->session;
    if (in->phase == LNV_DROP_PHASE_LEAVE) {
        f->leave += 1u;
        return;
    }
    f->x = in->position.x;
    f->y = in->position.y;
    f->mods = in->mods;
    f->allowed = in->allowed;
    if (f->over == 0u && in->phase == LNV_DROP_PHASE_OVER) {
        f->allowed_first = in->allowed;
        for (i = 0u; i < in->type_count; ++i) (void)lnv_test_addf(f->types, sizeof(f->types), strlen(f->types), "%s ", in->types[i]);
    }
    if (in->phase == LNV_DROP_PHASE_OVER) {
        LNV_CHECK(in->data == NULL && in->file_count == 0u);
        f->over += 1u;
    } else {
        f->drop += 1u;
        f->result = in->result;
        (void)snprintf(f->type, sizeof(f->type), "%s", in->type);
        (void)snprintf(f->text, sizeof(f->text), "%.*s", (int)in->data_size, in->data != NULL ? (const char *)in->data : "");
        f->files = in->file_count;
        f->skipped = in->skipped;
        for (i = 0u; i < in->file_count; ++i) (void)lnv_test_addf(f->file, sizeof(f->file), strlen(f->file), "%s;", in->files[i]);
    }
    out->action = (f->answer & in->allowed) != 0u || in->session != NULL ? f->answer : LNV_DRAG_ACTION_NONE;
    out->type = 0u;
}

static void dfx_live(void *user, LnvPlatform *p, uint32_t window_id)
{
    DragFx *f = (DragFx *)user;
    const int64_t now = lnv_time_now_ns();
    (void)window_id;
    atomic_store(&f->path.begun, true);
    f->frames += 1u;
    if (f->last_frame_ns != 0 && now - f->last_frame_ns > f->longest_ns) f->longest_ns = now - f->last_frame_ns;
    f->last_frame_ns = now;
    if (f->writes_early && f->frames == 10u) {
        LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-made-1.txt", "early", 5u, LNV_FS_REPLACE));
        LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-made-2.txt", NULL, 0u, LNV_FS_REPLACE));      /* as empty as ours, but another file */
    }
    if (f->give_up_after != 0u && f->frames == f->give_up_after) LNV_CHECK_OK(lnv_platform_cancel_drag(p, f->drag_id));
}

static void dfx_run(DragFx *f, int ms)
{
    const int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        LnvEvent e;
        @autoreleasepool {
            if (!lnv_platform_wait_event(f->p, 5 * LNV_NS_PER_MS, &e)) continue;
            if (e.type >= LNV_EVENT_DROP_BEGIN && e.type <= LNV_EVENT_DROP_COMPLETE) f->old_events += 1u;
            if (e.type == LNV_EVENT_POINTER_CANCEL) f->cancels += 1u;
            if ((e.type == LNV_EVENT_KEY_DOWN || e.type == LNV_EVENT_KEY_UP) && e.u.key.key == LNV_KEY_ESCAPE) f->escs += 1u;
            if (e.type == LNV_EVENT_DRAG_OUT_COMPLETE) {
                f->end = e.u.drag_out;
                f->ends += 1u;
            }
            if (f->want_drag && e.type == LNV_EVENT_POINTER_MOVE && e.u.pointer.buttons != 0u) {
                f->want_drag = false;
                f->started = lnv_platform_start_drag(f->p, f->w, &f->drag, &f->drag_id);
                atomic_store(&f->path.begun, true);
                if (f->started != LNV_OK) printf("  %s\n", lnv_context_last_error(f->ctx));
                if (f->give_up_at_once) LNV_CHECK_OK(lnv_platform_cancel_drag(f->p, f->drag_id));
                if (f->give_up_soon) {                     /* the search for events only returns when the drag is over */
                    NSTimer *t = [NSTimer timerWithTimeInterval:0.2 repeats:NO block:^(NSTimer *timer) {
                        (void)timer;
                        LNV_CHECK_OK(lnv_platform_cancel_drag(f->p, f->drag_id));
                    }];
                    [[NSRunLoop currentRunLoop] addTimer:t forMode:NSRunLoopCommonModes];
                }
            }
        }
    }
}

/* Until it has said `line`, or for three seconds. The platform runs meanwhile: it may want something of us. */
static bool dfx_wait_other(DragFx *f, const char *line)
{
    int i;
    for (i = 0; i < 300 && !other_said(&f->other, line); ++i) dfx_run(f, 10);
    return other_said(&f->other, line);
}

static void dfx_end_other(DragFx *f)
{
    Other *o = &f->other;
    f->gives = false;
    if (o->pid <= 0) return;
    (void)close(o->in);
    dfx_run(f, 100);
    other_gone(o);
}

/* Runs it to its end and returns what it has said, without the last end of line. */
static const char *dfx_ask_other(DragFx *f, const char *mode, const char *what)
{
    const char *args[3];
    int status, i;
    args[0] = mode;
    args[1] = what;
    args[2] = NULL;
    if (!other_start(&f->other, args)) return "";
    for (i = 0; i < 1000 && waitpid(f->other.pid, &status, WNOHANG) == 0; ++i) dfx_run(f, 10);
    other_hear(&f->other);
    (void)close(f->other.in);
    (void)close(f->other.out);
    f->other.pid = 0;
    if (f->other.len > 0u) f->other.said[f->other.len - 1u] = '\0';
    return f->other.said;
}

/* Our window is at 200..500 x 320..520, that of the other program at 560..760 x 320..520. */
static void dfx_drag(DragFx *f, double x0, double y0, double x1, double y1)
{
    int i;
    f->path.x0 = x0;
    f->path.y0 = y0;
    f->path.x1 = x1;
    f->path.y1 = y1;
    f->path.waits = true;
    atomic_store(&f->path.begun, false);
    atomic_store(&f->path.done, false);
    LNV_CHECK(pthread_create(&f->hand, NULL, mac_hand, &f->path) == 0);
    while (!atomic_load(&f->path.done)) {
        dfx_run(f, 10);
        other_hear(&f->other);
        if (f->gives && strstr(f->other.said, "begun") != NULL) atomic_store(&f->path.begun, true);
    }
    (void)pthread_join(f->hand, NULL);
    /* Until the source has heard of the end: that other program, or we. */
    for (i = 0; i < 300 && (f->gives ? strstr(f->other.said, "end ") == NULL : f->ends == 0u); ++i) {
        dfx_run(f, 10);
        other_hear(&f->other);
    }
    LNV_CHECK(i < 300);
    if (i == 300) {
        mac_say_who("the drag has not ended; from", x0, y0);
        mac_say_who("to", x1, y1);
        printf("  the other one: %s\n", f->other.said);
    }
    dfx_run(f, 200);
}

static void dfx_forget(DragFx *f)
{
    f->other.len = 0u;
    f->other.said[0] = '\0';
    f->want_drag = false;
    f->allowed_first = LNV_DRAG_ACTION_NONE;
    f->over = f->leave = f->drop = f->old_events = f->calls_in_wait = f->files = f->skipped = 0u;
    f->ends = f->frames = f->cancels = f->escs = f->give_up_after = 0u;
    f->give_up_at_once = f->give_up_soon = false;
    f->last_frame_ns = f->longest_ns = 0;
    f->types[0] = f->type[0] = f->text[0] = f->file[0] = '\0';
    f->result = LNV_ERR_UNKNOWN_YET;
    f->started = LNV_ERR_UNKNOWN_YET;
    f->session = NULL;
    f->writes_early = f->slow = false;
    f->path.esc = false;
    f->path.hold_ms = 150;
    memset(&f->end, 0, sizeof(f->end));
}

static void dfx_click(DragFx *f, double x, double y)
{
    mac_mouse(kCGEventMouseMoved, x, y);
    dfx_run(f, 50);
    mac_mouse(kCGEventLeftMouseDown, x, y);
    dfx_run(f, 50);
    mac_mouse(kCGEventLeftMouseUp, x, y);
    dfx_run(f, 300);
}

static bool dfx_init(DragFx *f)
{
    const char *mouse = getenv("LNV_TEST_MOUSE");
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LnvNativeSurface s;
    memset(f, 0, sizeof(*f));
    if (mouse == NULL || mouse[0] != '1') {
        printf("  not run: it moves the mouse (LNV_TEST_MOUSE=1)\n");
        return false;
    }
    dfx_forget(f);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect drags";
    d.title = "Drags";
    d.width = 300;
    d.height = 200;
    d.flags = LNV_PLATFORM_WINDOW_BORDERLESS;
    LNV_CHECK_OK(lnv_context_create(NULL, &f->ctx));
    if (f->ctx == NULL || lnv_platform_create(f->ctx, &pd, &f->p) != LNV_OK || lnv_platform_window_create(f->p, &d, &f->w) != LNV_OK ||
        lnv_platform_window_native_surface(f->w, &s) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "no window: %s", f->ctx != NULL ? lnv_context_last_error(f->ctx) : "");
        if (f->p != NULL) lnv_platform_destroy(f->p);
        if (f->ctx != NULL) lnv_context_destroy(f->ctx);
        return false;
    }
    f->ns = ((NSView *)s.window).window;
    [f->ns setFrameOrigin:NSMakePoint(200, 320)];
    [f->ns orderFrontRegardless];
    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f->p, dfx_live, f));
    dfx_run(f, 200);
    return true;
}

static void dfx_done(DragFx *f)
{
    dfx_end_other(f);
    lnv_platform_window_destroy(f->w);
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
}

static bool dfx_other(DragFx *f, const char *a, const char *b, const char *c, const char *d)
{
    const char *args[5];
    args[0] = a;
    args[1] = b;
    args[2] = c;
    args[3] = d;
    args[4] = NULL;
    dfx_forget(f);
    f->gives = strcmp(a, "give") == 0;
    if (other_start(&f->other, args) && dfx_wait_other(f, "ready")) {
        if (strcmp(a, "take") == 0) dfx_click(f, 250, 500);        /* SDL keeps the click for itself that brings a window to the front */
        return true;
    }
    lnv_test_failf(__FILE__, __LINE__, "the other program does not start");
    return false;
}

/* ==== Another program drags something over our window ============================================================== */

static void test_cocoa_drop(void)
{
    DragFx f;
    if (!dfx_init(&f)) return;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(f.p, dfx_drop, &f));

    f.answer = LNV_DRAG_ACTION_COPY;
    if (dfx_other(&f, "give", "text", NULL, NULL)) {
        dfx_drag(&f, 660, 420, 350, 400);
        printf("  text: over %u, types %s, allowed 0x%x, at %.0f %.0f\n", f.over, f.types, f.allowed_first, (double)f.x, (double)f.y);
        LNV_CHECK(f.over > 5u);
        LNV_CHECK_EQ_U64(f.drop, 1u);
        LNV_CHECK_EQ_U64(f.leave, 0u);
        LNV_CHECK_EQ_U64(f.old_events, 0u);                /* SDL has heard nothing of it */
        LNV_CHECK_EQ_STR(f.types, "text/plain ");
        LNV_CHECK_EQ_STR(f.type, "text/plain");
        LNV_CHECK_EQ_STR(f.text, "Gr\xC3\xBC\xC3\x9F" "e \xE4\xB8\xAD\xE6\x96\x87");
        LNV_CHECK_OK(f.result);
        LNV_CHECK_EQ_U64(f.allowed_first, LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK);
        LNV_CHECK(f.x > 148.0f && f.x < 152.0f && f.y > 118.0f && f.y < 122.0f);     /* 350 - 200, and 520 - 400 from the top */
        LNV_CHECK(f.session == NULL);
        LNV_CHECK(dfx_wait_other(&f, "end copy"));

        /* Moved: the other one hears it. */
        dfx_forget(&f);
        f.answer = LNV_DRAG_ACTION_MOVE;
        dfx_drag(&f, 660, 420, 350, 400);
        LNV_CHECK_EQ_U64(f.drop, 1u);
        LNV_CHECK(dfx_wait_other(&f, "end move"));

        /* Nobody wants it. */
        dfx_forget(&f);
        f.answer = LNV_DRAG_ACTION_NONE;
        dfx_drag(&f, 660, 420, 350, 400);
        LNV_CHECK(f.over > 5u);
        LNV_CHECK_EQ_U64(f.drop, 0u);
        LNV_CHECK_EQ_U64(f.leave, 1u);
        LNV_CHECK(dfx_wait_other(&f, "end none"));

        /* Given up with Esc over our window. */
        dfx_forget(&f);
        f.answer = LNV_DRAG_ACTION_COPY;
        f.path.esc = true;
        dfx_drag(&f, 660, 420, 350, 400);
        LNV_CHECK_EQ_U64(f.drop, 0u);
        LNV_CHECK_EQ_U64(f.leave, 1u);
        LNV_CHECK(dfx_wait_other(&f, "end none"));
    }
    dfx_end_other(&f);

    if (dfx_other(&f, "give", "html", NULL, NULL)) {
        f.answer = LNV_DRAG_ACTION_COPY;
        dfx_drag(&f, 660, 420, 350, 400);
        printf("  html: types %s, %s\n", f.types, f.text);
        LNV_CHECK_EQ_STR(f.types, "text/html text/plain ");
        LNV_CHECK_EQ_STR(f.type, "text/html");
        LNV_CHECK_EQ_STR(f.text, "<b>\xE4\xB8\xAD</b>");
    }
    dfx_end_other(&f);

    (void)close(open("/tmp/lnv \xE4\xB8\x80.txt", O_CREAT | O_WRONLY, 0644));
    (void)close(open("/tmp/lnv2.txt", O_CREAT | O_WRONLY, 0644));
    if (dfx_other(&f, "give", "files", "/tmp/lnv \xE4\xB8\x80.txt", "/tmp/lnv2.txt")) {
        f.answer = LNV_DRAG_ACTION_COPY;
        dfx_drag(&f, 660, 420, 350, 400);
        printf("  files: over %u, drop %u, types %s, allowed 0x%x, %u: %s\n", f.over, f.drop, f.types, f.allowed_first, f.files, f.file);
        LNV_CHECK(strncmp(f.types, "text/uri-list ", 14u) == 0);
        LNV_CHECK_EQ_U64(f.allowed_first & LNV_DRAG_ACTION_MOVE, 0u);       /* that program would delete them */
        LNV_CHECK_EQ_U64(f.files, 2u);
        LNV_CHECK_EQ_STR(f.file, "/tmp/lnv \xE4\xB8\x80.txt;/tmp/lnv2.txt;");
        LNV_CHECK_EQ_U64(f.skipped, 0u);
    }
    dfx_end_other(&f);

    /* One here and one on another computer: macOS does not bring that one, so nobody can say that it is missing. */
    if (dfx_other(&f, "give", "web", "/tmp/lnv2.txt", NULL)) {
        f.answer = LNV_DRAG_ACTION_COPY;
        dfx_drag(&f, 660, 420, 350, 400);
        LNV_CHECK_EQ_STR(f.file, "/tmp/lnv2.txt;");
    }
    dfx_end_other(&f);

    if (dfx_other(&f, "give", "web", NULL, NULL)) {        /* a file on another computer: opening it would go there */
        f.answer = LNV_DRAG_ACTION_COPY;
        dfx_drag(&f, 660, 420, 350, 400);
        printf("  a file elsewhere: over %u, drop %u\n", f.over, f.drop);
        LNV_CHECK_EQ_U64(f.files, 0u);                     /* macOS does not even bring it */
    }
    dfx_end_other(&f);

    /* Without the handler SDL's events come again. */
    LNV_CHECK_OK(lnv_platform_set_drop_handler(f.p, NULL, NULL));
    if (dfx_other(&f, "give", "text", NULL, NULL)) {
        dfx_drag(&f, 660, 420, 350, 400);
        LNV_CHECK_EQ_U64(f.over, 0u);
        LNV_CHECK(f.old_events > 0u);
    }
    dfx_done(&f);
}

/* ==== We drag something ============================================================================================ */

typedef struct Goods {
    DragFx *f;
    uint32_t text, html, own, list, made, released;
    LnvResult make;
    bool made_before_release;
    bool main_only;
} Goods;

static LnvResult goods_provide(void *user, const char *type, LnvStrBuf *out)
{
    Goods *g = (Goods *)user;
    const char *s = "";
    g->main_only = g->main_only && [NSThread isMainThread];
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_clear(g->f->p), LNV_ERR_PRECONDITION);
    if (strcmp(type, "text/plain") == 0) {
        g->text += 1u;
        s = "made late";
    } else if (strcmp(type, "text/html") == 0) {
        g->html += 1u;
        s = "<i>\xE4\xB8\xAD</i>";
    } else if (strcmp(type, "application/x-lunivect-test") == 0) {
        g->own += 1u;
        s = "own";
    } else {
        g->list += 1u;
        atomic_store(&g->f->path.begun, true);
        while (g->f->slow && !atomic_load(&g->f->path.done)) usleep(1000);
        s = "file:///tmp/lnv-made-1.txt\r\nfile:///tmp/lnv-made-2.txt\r\n";
    }
    return lnv_strbuf_append(out, lnv_str_make(s, strlen(s)));
}

static bool is_there(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static LnvResult goods_make(void *user)
{
    Goods *g = (Goods *)user;
    LNV_CHECK(!is_there("/tmp/lnv-made-1.txt") && !is_there("/tmp/lnv-made-2.txt"));          /* the place is as the application knows it */
    g->made += 1u;
    g->made_before_release = g->made_before_release || (NSEvent.pressedMouseButtons & 1u) != 0u;
    usleep(200000);                    /* whoever takes them has to wait for this */
    if (g->make == LNV_OK) {
        LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-made-1.txt", "made", 4u, 0u));
        LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-made-2.txt", "made", 4u, 0u));
    }
    return g->make;
}

static void goods_release(void *user) { ((Goods *)user)->released += 1u; }

static LnvDataOffer goods_offer(Goods *g, DragFx *f, const char *const *types, uint32_t count, bool files)
{
    LnvDataOffer o = lnv_data_offer_default();
    memset(g, 0, sizeof(*g));
    g->f = f;
    g->main_only = true;
    o.types = types;
    o.type_count = count;
    o.provide = goods_provide;
    o.release = goods_release;
    o.make_files = files ? goods_make : NULL;
    o.user = g;
    return o;
}

static void test_cocoa_drag_out(void)
{
    static const char *const text[] = {"text/html", "text/plain", "application/x-lunivect-test"};
    static const char *const files[] = {"text/uri-list"};
    DragFx f;
    Goods g;
    LnvDataOffer o;
    LnvClipboardItem list;
    int token = 0, i;
    if (!dfx_init(&f)) return;
    (void)unlink("/tmp/lnv-made-1.txt");
    (void)unlink("/tmp/lnv-made-2.txt");

    if (dfx_other(&f, "take", "copy", NULL, NULL)) {
        o = goods_offer(&g, &f, text, 3u, false);
        f.drag = lnv_drag_desc_default();
        f.drag.allowed_actions = LNV_DRAG_ACTION_COPY;
        f.drag.offer = &o;
        f.want_drag = true;
        f.path.hold_ms = 400;
        dfx_drag(&f, 350, 420, 660, 420);
        other_hear(&f.other);
        printf("  out: %u frames, longest gap %.1f ms, made text %u html %u own %u\n%s", f.frames, (double)f.longest_ns / 1e6, g.text, g.html, g.own, f.other.said);
        LNV_CHECK_OK(f.started);
        LNV_CHECK_EQ_U64(f.ends, 1u);
        LNV_CHECK_EQ_U64(f.cancels, 1u);
        LNV_CHECK(f.end.accepted && f.end.action == LNV_DRAG_ACTION_COPY && !f.end.remove_source && f.end.result == LNV_OK);
        LNV_CHECK(f.end.dropped && f.end.outside);
        LNV_CHECK(f.end.x > 458.0f && f.end.x < 462.0f && f.end.y > 98.0f && f.end.y < 102.0f);
        LNV_CHECK(f.frames > 20u);                         /* in about 0.8 s */
        LNV_CHECK(other_said(&f.other, "enter copy"));
        LNV_CHECK(other_said(&f.other, "text made late"));
        LNV_CHECK(other_said(&f.other, "shown \xE4\xB8\xAD"));               /* not "ä¸­" */
        LNV_CHECK(g.text == 1u && g.html == 1u && g.own == 0u && g.main_only);
        LNV_CHECK_EQ_U64(g.released, 1u);

        /* Files that are made when they have been dropped, and before the other one looks. */
        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);
        f.want_drag = true;
        dfx_drag(&f, 350, 420, 660, 420);
        other_hear(&f.other);
        printf("%s", f.other.said);
        LNV_CHECK(other_said(&f.other, "file /tmp/lnv-made-1.txt there"));
        LNV_CHECK(other_said(&f.other, "file /tmp/lnv-made-2.txt there"));
        LNV_CHECK(g.made == 1u && !g.made_before_release && g.released == 1u);
        LNV_CHECK(f.end.accepted);

        /* They could not be made: nothing was dropped. */
        (void)unlink("/tmp/lnv-made-1.txt");
        (void)unlink("/tmp/lnv-made-2.txt");
        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);
        g.make = LNV_ERR_IO;
        f.want_drag = true;
        dfx_drag(&f, 350, 420, 660, 420);
        other_hear(&f.other);
        printf("%s", f.other.said);
        LNV_CHECK(strstr(f.other.said, "file ") == NULL);
        LNV_CHECK(!f.end.accepted && f.end.result == LNV_ERR_IO && f.end.action == LNV_DRAG_ACTION_NONE);
        LNV_CHECK_EQ_U64(g.released, 1u);
        LNV_CHECK(!is_there("/tmp/lnv-made-1.txt") && !is_there("/tmp/lnv-made-2.txt"));

        /* The program gives up. */
        dfx_forget(&f);
        o = goods_offer(&g, &f, text, 3u, false);
        f.want_drag = true;
        f.path.hold_ms = 1500;
        f.give_up_after = 20u;
        dfx_drag(&f, 350, 420, 660, 420);
        LNV_CHECK_EQ_U64(f.ends, 1u);
        LNV_CHECK(!f.end.accepted && !f.end.dropped && f.end.result == LNV_OK);
        LNV_CHECK(strstr(f.other.said, "drop") == NULL);
        LNV_CHECK_EQ_U64(g.released, 1u);
        LNV_CHECK_EQ_U64(f.escs, 0u);                      /* nobody has pressed it */

        /* Also before the system has begun, and where nobody waits for the end of the drag. */
        for (i = 0; i < 2; ++i) {
            dfx_forget(&f);
            f.drag.offer = NULL;
            f.drag.text_utf8 = "given up";
            f.want_drag = true;
            f.path.hold_ms = 600;
            f.give_up_at_once = i == 0;
            f.give_up_soon = i == 1;
            dfx_drag(&f, 350, 420, 660, 420);
            dfx_run(&f, 300);
            printf("  given up %s: %u ends, %u times Esc, dropped %d\n", i == 0 ? "at once" : "on the way", f.ends, f.escs, f.end.dropped);
            LNV_CHECK_EQ_U64(f.ends, 1u);
            LNV_CHECK(!f.end.accepted && !f.end.dropped);
            LNV_CHECK_EQ_U64(f.escs, 0u);
        }
        f.drag.text_utf8 = NULL;

        /* So does the user. */
        dfx_forget(&f);
        f.drag.offer = &o;
        o = goods_offer(&g, &f, text, 3u, false);
        f.want_drag = true;
        f.path.esc = true;
        dfx_drag(&f, 350, 420, 660, 420);
        LNV_CHECK_EQ_U64(f.ends, 1u);
        LNV_CHECK(!f.end.accepted && !f.end.dropped);
        LNV_CHECK_EQ_U64(g.released, 1u);
    }
    dfx_end_other(&f);

    if (dfx_other(&f, "take", "move", NULL, NULL)) {
        o = goods_offer(&g, &f, text, 3u, false);
        f.drag = lnv_drag_desc_default();
        f.drag.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
        f.drag.offer = &o;
        f.want_drag = true;
        dfx_drag(&f, 350, 420, 660, 420);
        LNV_CHECK(f.end.accepted && f.end.action == LNV_DRAG_ACTION_MOVE && f.end.remove_source);

        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);          /* whoever moves files has moved them */
        f.want_drag = true;
        dfx_drag(&f, 350, 420, 660, 420);
        LNV_CHECK(f.end.accepted && f.end.action == LNV_DRAG_ACTION_MOVE && !f.end.remove_source);

        /* Also if they come as a list, and nobody waits for the end of the drag. */
        LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-made-1.txt", "made", 4u, LNV_FS_REPLACE));
        dfx_forget(&f);
        memset(&list, 0, sizeof(list));
        list.mime_type = "text/uri-list";
        list.data = (const uint8_t *)"file:///tmp/lnv-made-1.txt\r\n";
        list.size = 28u;
        f.drag.offer = NULL;
        f.drag.mime_items = &list;
        f.drag.mime_count = 1u;
        f.want_drag = true;
        dfx_drag(&f, 350, 420, 660, 420);
        printf("  a list of files, moved: accepted %d, action 0x%x, delete %d\n", f.end.accepted, f.end.action, f.end.remove_source);
        LNV_CHECK(f.end.accepted && f.end.action == LNV_DRAG_ACTION_MOVE && !f.end.remove_source);
        (void)unlink("/tmp/lnv-made-1.txt");
    }
    dfx_end_other(&f);

    /* Over our own window: it knows the drag, and may move what other programs may not. */
    LNV_CHECK_OK(lnv_platform_set_drop_handler(f.p, dfx_drop, &f));
    dfx_forget(&f);
    o = goods_offer(&g, &f, text + 2, 1u, false);
    f.answer = LNV_DRAG_ACTION_MOVE;
    f.drag = lnv_drag_desc_default();
    f.drag.allowed_actions = LNV_DRAG_ACTION_COPY;
    f.drag.offer = &o;
    f.drag.session = &token;
    f.want_drag = true;
    dfx_drag(&f, 250, 420, 450, 420);
    printf("  own: over %u, types %s\n", f.over, f.types);
    LNV_CHECK(f.over > 5u && f.drop == 1u && f.session == &token);
    LNV_CHECK(strstr(f.types, "application/x-lunivect-test") != NULL);
    LNV_CHECK_EQ_U64(g.own, 0u);                           /* a session needs no copy */
    LNV_CHECK(f.end.accepted && f.end.action == LNV_DRAG_ACTION_COPY && !f.end.remove_source);    /* as on the other systems */
    LNV_CHECK(f.end.dropped && !f.end.outside);

    /* Nobody takes it where no window is. */
    dfx_forget(&f);
    o = goods_offer(&g, &f, text + 2, 1u, false);
    f.want_drag = true;
    dfx_drag(&f, 350, 420, 350, 250);
    LNV_CHECK(f.end.dropped && f.end.outside);
    LNV_CHECK_EQ_U64(f.leave, 1u);

    /* The Finder takes files that are not there yet, and copies what they have in the end. Given up: nothing is left behind. */
    {
        NSString *copy = [NSHomeDirectory() stringByAppendingPathComponent:@"Desktop/lnv-made-1.txt"];
        NSString *got = nil;
        int tries;
        (void)unlink("/tmp/lnv-made-1.txt");
        (void)unlink("/tmp/lnv-made-2.txt");
        (void)unlink(copy.fileSystemRepresentation);
        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);
        f.drag.session = NULL;
        f.want_drag = true;
        dfx_drag(&f, 350, 420, 350, 200);
        for (tries = 0; tries < 300 && got.length == 0u; ++tries) {
            dfx_run(&f, 10);
            got = [NSString stringWithContentsOfFile:copy encoding:NSUTF8StringEncoding error:NULL];
        }
        printf("  the Finder: %s, accepted %d\n", got != nil ? got.UTF8String : "nothing", f.end.accepted);
        LNV_CHECK([got isEqualToString:@"made"]);
        LNV_CHECK(f.end.accepted && f.end.action == LNV_DRAG_ACTION_COPY);
        (void)unlink(copy.fileSystemRepresentation);
        (void)unlink([NSHomeDirectory() stringByAppendingPathComponent:@"Desktop/lnv-made-2.txt"].fileSystemRepresentation);
        (void)unlink("/tmp/lnv-made-1.txt");
        (void)unlink("/tmp/lnv-made-2.txt");

        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);
        f.want_drag = true;
        f.path.esc = true;
        dfx_drag(&f, 350, 420, 350, 200);
        LNV_CHECK(g.made == 0u && g.released == 1u && !f.end.accepted);
        LNV_CHECK(!is_there("/tmp/lnv-made-1.txt") && !is_there("/tmp/lnv-made-2.txt"));

        /* A file that the application has written by itself meanwhile is its own. */
        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);
        f.want_drag = true;
        f.path.esc = true;
        f.writes_early = true;
        dfx_drag(&f, 350, 420, 350, 200);
        got = [NSString stringWithContentsOfFile:@"/tmp/lnv-made-1.txt" encoding:NSUTF8StringEncoding error:NULL];
        LNV_CHECK([got isEqualToString:@"early"]);
        LNV_CHECK(is_there("/tmp/lnv-made-2.txt"));
        (void)unlink("/tmp/lnv-made-1.txt");

        /* One that was there before the drag is not touched. The other place is free, and free again afterwards. */
        LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-made-1.txt", "before", 6u, 0u));
        (void)unlink("/tmp/lnv-made-2.txt");
        dfx_forget(&f);
        o = goods_offer(&g, &f, files, 1u, true);
        f.want_drag = true;
        f.path.esc = true;
        dfx_drag(&f, 350, 420, 350, 200);
        got = [NSString stringWithContentsOfFile:@"/tmp/lnv-made-1.txt" encoding:NSUTF8StringEncoding error:NULL];
        LNV_CHECK([got isEqualToString:@"before"]);
        LNV_CHECK(g.made == 0u && !is_there("/tmp/lnv-made-2.txt"));
        (void)unlink("/tmp/lnv-made-1.txt");
    }

    /* The button is released before the system has begun: that event still waits, so it ends at once, as if dropped there. */
    dfx_forget(&f);
    o = goods_offer(&g, &f, files, 1u, true);
    f.want_drag = true;
    f.slow = true;
    f.give_up_after = 300u;
    dfx_drag(&f, 350, 420, 350, 200);
    printf("  released too early: %u frames, %s, accepted %d\n", f.frames, lnv_result_name(f.started), f.end.accepted);
    LNV_CHECK_OK(f.started);
    LNV_CHECK(f.frames < 200u && f.ends == 1u && f.end.dropped && !f.end.accepted);
    LNV_CHECK(g.made == 1u && g.released == 1u);
    (void)unlink("/tmp/lnv-made-1.txt");
    (void)unlink("/tmp/lnv-made-2.txt");
    dfx_done(&f);
}

/* ==== The clipboard ================================================================================================ */

static void read_done(void *user, LnvResult r, const char *type, const uint8_t *data, size_t size)
{
    DragFx *f = (DragFx *)user;
    f->result = r;
    (void)snprintf(f->type, sizeof(f->type), "%s", type);
    (void)snprintf(f->text, sizeof(f->text), "%.*s", (int)size, data != NULL ? (const char *)data : "");
    f->drop += 1u;
}

static void test_cocoa_clipboard(void)
{
    static const char *const all[] = {"text/html", "text/plain", "application/x-lunivect-test"};
    static const char *const files[] = {"text/uri-list"};
    DragFx f;
    Goods g, g2;
    LnvDataOffer o;
    LnvClipboardItem item;
    LnvEvent e;
    uint8_t *data = NULL;
    size_t size = 0u;
    uint64_t id = 0u;
    if (!dfx_init(&f)) return;

    o = goods_offer(&g, &f, all, 3u, false);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &o));
    dfx_run(&f, 100);
    LNV_CHECK(g.text == 0u && g.html == 0u && g.own == 0u && g.released == 0u);      /* nobody has asked */
    LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "public.utf8-plain-text"), "made late");
    LNV_CHECK(g.text == 1u && g.html == 0u);
    LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "public.html"), "<meta charset='utf-8'><i>\xE4\xB8\xAD</i>");
    LNV_CHECK_EQ_U64(g.html, 1u);
    /* We read our own. */
    LNV_CHECK_OK(lnv_platform_clipboard_get_data(f.p, "text/html", &data, &size));
    LNV_CHECK(size == 10u && data != NULL && memcmp(data, "<i>\xE4\xB8\xAD</i>", 10u) == 0);
    lnv_platform_clipboard_free(f.p, data);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "application/x-lunivect-test", read_done, &f, &id));
    LNV_CHECK_EQ_U64(f.drop, 0u);
    dfx_run(&f, 100);
    LNV_CHECK_EQ_U64(f.drop, 1u);
    LNV_CHECK_OK(f.result);
    LNV_CHECK_EQ_STR(f.text, "own");
    LNV_CHECK(g.main_only && g.released == 0u);

    /* Another one of ours, then something else of ours, then another program: each time the one before is released, once. */
    o = goods_offer(&g2, &f, all, 3u, false);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &o));
    LNV_CHECK_EQ_U64(g.released, 1u);
    item.mime_type = "text/plain";
    item.data = (const uint8_t *)"now";
    item.size = 3u;
    LNV_CHECK_OK(lnv_platform_clipboard_set_data(f.p, &item, 1u));
    printf("  released by our own clipboard_set_data: at once %u", g2.released);
    (void)lnv_platform_poll_event(f.p, &e);
    printf(", after the next look for events %u\n", g2.released);
    LNV_CHECK_EQ_U64(g2.released, 1u);
    o = goods_offer(&g2, &f, all, 3u, false);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &o));
    (void)dfx_ask_other(&f, "write", "from elsewhere");
    dfx_run(&f, 1200);
    LNV_CHECK_EQ_U64(g2.released, 1u);
    LNV_CHECK_EQ_U64(g.released, 1u);

    /* Files: macOS wants to know at once where they are, so they are made when they are copied. */
    (void)unlink("/tmp/lnv-made-1.txt");
    (void)unlink("/tmp/lnv-made-2.txt");
    o = goods_offer(&g, &f, files, 1u, true);
    g.make = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &o), LNV_ERR_IO);
    LNV_CHECK(g.made == 1u && g.released == 0u);            /* it is still ours, and what was there stays */
    LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "public.utf8-plain-text"), "from elsewhere");
    o = goods_offer(&g, &f, files, 1u, true);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &o));
    LNV_CHECK_EQ_U64(g.made, 1u);
    LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "all"), "file /tmp/lnv-made-1.txt there\nfile /tmp/lnv-made-2.txt there");
    LNV_CHECK_EQ_U64(g.made, 1u);
    LNV_CHECK(lnv_platform_clipboard_has_format(f.p, "text/uri-list"));
    data = NULL;
    LNV_CHECK_OK(lnv_platform_clipboard_get_data(f.p, "text/uri-list", &data, &size));
    LNV_CHECK(data != NULL && size == 56u && memcmp(data, "file:///tmp/lnv-made-1.txt\r\nfile:///tmp/lnv-made-2.txt\r\n", size) == 0);
    lnv_platform_clipboard_free(f.p, data);

    /* A list that is there already. */
    item.mime_type = "text/uri-list";
    item.data = (const uint8_t *)"file:///tmp/lnv-made-1.txt\r\nfile:///tmp/lnv-made-2.txt\r\n";
    item.size = 56u;
    LNV_CHECK_OK(lnv_platform_clipboard_set_data(f.p, &item, 1u));
    LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "all"), "file /tmp/lnv-made-1.txt there\nfile /tmp/lnv-made-2.txt there");

    /* It stays when it is written, and when the platform ends. */
    o = goods_offer(&g, &f, all, 3u, false);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &o));
    LNV_CHECK_OK(lnv_platform_clipboard_flush(f.p));
    LNV_CHECK(g.text == 1u && g.html == 1u && g.own == 1u && g.released == 1u);
    LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "public.utf8-plain-text"), "made late");
    LNV_CHECK_EQ_U64(g.text, 1u);
    o = goods_offer(&g, &f, all, 3u, false);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &o));
    lnv_platform_window_destroy(f.w);
    lnv_platform_destroy(f.p);
    LNV_CHECK(g.text == 1u && g.released == 1u);
    f.p = NULL;
    {
        LnvPlatformDesc pd = lnv_platform_desc_default();
        pd.backend = LNV_PLATFORM_BACKEND_SDL3;
        LNV_CHECK_OK(lnv_platform_create(f.ctx, &pd, &f.p));
    }
    if (f.p != NULL) {
        LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "public.utf8-plain-text"), "made late");
        LNV_CHECK_EQ_STR(dfx_ask_other(&f, "read", "public.html"), "<meta charset='utf-8'><i>\xE4\xB8\xAD</i>");
        LNV_CHECK_OK(lnv_platform_clipboard_clear(f.p));
        lnv_platform_destroy(f.p);
    }
    (void)unlink("/tmp/lnv-made-1.txt");
    (void)unlink("/tmp/lnv-made-2.txt");
    lnv_context_destroy(f.ctx);
}

LNV_TEST_SUITE(drag_cocoa) = {
    {"conformance.platform.cocoa.drop", test_cocoa_drop},
    {"conformance.platform.cocoa.drag_out", test_cocoa_drag_out},
    {"conformance.platform.cocoa.clipboard", test_cocoa_clipboard},
};
LNV_TEST_SUITE_COUNT(drag_cocoa);
