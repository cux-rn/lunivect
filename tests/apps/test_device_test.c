/*
 * examples/device-test: what it writes down, and its pages at the sizes of an iPhone and an iPad (T7-IOS-01). The program itself is
 * for a real device; this is what can be wrong before that.
 * SPDX-License-Identifier: MIT
 */
#include "files_fixture.h"
#include "bench_arguments.h"
#include "frame_pace.h"
#include "golden.h"
#include "lnv_test.h"
#include "color.h"
#include "desk.h"
#include "system.h"
#include "typing.h"
#include "report.h"
#include "sound.h"
#include "voice.h"

#include "a11y_tree.h"

#include "lunivect/core/files.h"
#include "lunivect/ui_drag.h"
#include "lunivect/render2d_text.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ==== The file =============================================================================== */

/* The report is open while it is read, which lnv_fs_read_all does not do on Windows: a copy is. */
static char *read_text(const char *path, size_t *out_len)
{
    static char text[DT_REPORT_MAX_BYTES];
    LnvStrBuf copy;
    void *data = NULL;
    size_t len = 0u;
    lnv_strbuf_init(&copy, lnv_default_allocator());
    if (lnv_strbuf_appendf(&copy, "%s.read", path) != LNV_OK || lnv_fs_copy_file(path, lnv_strbuf_cstr(&copy), NULL) != LNV_OK ||
        lnv_fs_read_all(lnv_native_file_system(), lnv_strbuf_cstr(&copy), lnv_default_allocator(), sizeof(text) - 1u, &data, &len) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s cannot be read", path);
        len = 0u;
    } else if (len != 0u) {
        memcpy(text, data, len);
    }
    text[len] = '\0';
    if (data != NULL) lnv_free(lnv_default_allocator(), data, len + 1u, 1u);
    (void)lnv_fs_remove(lnv_strbuf_cstr(&copy));
    lnv_strbuf_destroy(&copy);
    *out_len = len;
    return text;                 /* good until the next call */
}

static void test_kept(void)
{
    FilesFolder f;
    char file[600], old[600];
    DtReport r;
    char *text;
    size_t len;
    LNV_REQUIRE(files_folder_begin(&f, "device_test"));
    (void)snprintf(file, sizeof(file), "%s", files_in(&f, DT_REPORT_NAME));
    (void)snprintf(old, sizeof(old), "%s", files_in(&f, DT_REPORT_OLD_NAME));
    LNV_CHECK(!files_exists(old));

    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    LNV_CHECK_EQ_U64(r.run, 1u);
    LNV_CHECK(!r.broke_off);
    dt_report_mark(&r, DT_MARK_ACTIVE);
    dt_report_line(&r, "%s %d\nx", "一行", 7);
    /* It is there although nothing has been closed: that is what a crash leaves. */
    text = read_text(file, &len);
    LNV_CHECK(strstr(text, "一行 7 x\n") != NULL);
    LNV_CHECK(strncmp(text, "==== 第 1 次打开 20", strlen("==== 第 1 次打开 20")) == 0);
    dt_report_close(&r);

    /* The next run knows, keeps what was there, and counts on. */
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    LNV_CHECK_EQ_U64(r.run, 2u);
    LNV_CHECK(r.broke_off);
    dt_report_mark(&r, DT_MARK_ACTIVE);
    dt_report_mark(&r, DT_MARK_BACKGROUND);
    dt_report_close(&r);
    text = read_text(file, &len);
    LNV_CHECK(strstr(text, "一行 7 x\n") != NULL);
    LNV_CHECK(strstr(text, "没有正常结束\n") != NULL);

    /* Ended while it was in the background: that is not a crash. Neither is an end of its own. */
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    LNV_CHECK_EQ_U64(r.run, 3u);
    LNV_CHECK(!r.broke_off);
    dt_report_mark(&r, DT_MARK_ACTIVE);
    dt_report_mark(&r, DT_MARK_END);
    dt_report_close(&r);
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    LNV_CHECK(!r.broke_off);
    dt_report_close(&r);
    dt_report_line(&r, "after the end");     /* does nothing */
    /* It broke off before it was ever in the foreground: that counts too. */
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    LNV_CHECK(r.broke_off);
    dt_report_close(&r);
    files_folder_end(&f);
}

/* A computer puts a file there, and that counts once. */
static void test_asked(void)
{
    FilesFolder f;
    LNV_REQUIRE(files_folder_begin(&f, "device_test_asked"));
    LNV_CHECK(!dt_report_asked(f.path));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "self-test.txt"), "", 0u, 0u));
    LNV_CHECK(!dt_report_asked(f.path) && files_exists(files_in(&f, "self-test.txt")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, DT_REPORT_ASK_NAME), "", 0u, 0u));
    LNV_CHECK(dt_report_asked(f.path) && !files_exists(files_in(&f, DT_REPORT_ASK_NAME)));
    LNV_CHECK(!dt_report_asked(f.path));
    files_folder_end(&f);
}

static void test_long(void)
{
    static char big[DT_REPORT_MAX_BYTES + 16u];
    char line[1300];
    FilesFolder f;
    char file[600], old[600];
    DtReport r;
    LnvFileInfo info;
    char *text, *end;
    size_t len, i;
    LNV_REQUIRE(files_folder_begin(&f, "device_test"));
    (void)snprintf(file, sizeof(file), "%s", files_in(&f, DT_REPORT_NAME));
    (void)snprintf(old, sizeof(old), "%s", files_in(&f, DT_REPORT_OLD_NAME));
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    for (i = 0u; i + 3u < sizeof(line); i += 3u) memcpy(line + i, "长", 3u);
    line[i] = '\0';
    dt_report_line(&r, "%s", line);
    dt_report_line(&r, "next");
    dt_report_close(&r);
    text = read_text(file, &len);
    LNV_CHECK(lnv_utf8_validate(text, len, NULL));                    /* cut between letters */
    end = strstr(text, "长");
    LNV_REQUIRE(end != NULL && strchr(end, '\n') != NULL);
    LNV_CHECK(strchr(end, '\n') - end <= 400 && strchr(end, '\n') - end > 390);
    LNV_CHECK(strstr(text, "  next\n") != NULL);

    /* A file that has grown too large is put aside, not thrown away. */
    memset(big, 'a', sizeof(big));
    big[sizeof(big) - 1u] = '\n';
    LNV_CHECK(lnv_fs_write_all(file, big, sizeof(big), LNV_FS_REPLACE) == LNV_OK);
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), f.path) == LNV_OK);
    LNV_CHECK_EQ_U64(r.run, 1u);
    dt_report_close(&r);
    info = lnv_file_info_default();
    LNV_CHECK(lnv_fs_stat(old, 0u, &info) == LNV_OK);
    LNV_CHECK_EQ_U64(info.byte_size, sizeof(big));
    text = read_text(file, &len);
    LNV_CHECK(len < 200u);

    /* A folder that is not there. */
    LNV_CHECK(snprintf(line, sizeof(line), "%s/none/none", f.path) > 0);
    LNV_CHECK(dt_report_open(&r, lnv_default_allocator(), line) == LNV_ERR_IO);
    dt_report_line(&r, "does nothing");
    dt_report_close(&r);
    files_folder_end(&f);
}

/* ==== Frames ================================================================================== */

static void test_frames(void)
{
    DtFrames f;
    int64_t t = 5000000000;
    uint32_t i;
    dt_frames_begin(&f, 120u);
    LNV_CHECK(dt_frames_per_second(&f) == 0.0f && !dt_frames_full_speed(&f));
    /* Half a second at 60 while the display gets faster: not counted. */
    for (i = 0u; i < 30u; ++i) dt_frames_add(&f, t += 16666667);
    LNV_CHECK_EQ_U64(f.count, 0u);
    for (i = 0u; i < 240u; ++i) dt_frames_add(&f, t += 8333333);
    LNV_CHECK(f.count > 235u && f.late <= 1u);
    LNV_CHECK_NEAR(dt_frames_per_second(&f), 120.0, 1.0);
    LNV_CHECK(dt_frames_full_speed(&f));
    LNV_CHECK(dt_frames_at(&f, 60.0f) && dt_frames_at(&f, 120.0f) && !dt_frames_at(&f, 130.0f) && !dt_frames_at(&f, 0.0f));
    LNV_CHECK(f.lagged == 0u);
    dt_frames_lag(&f, 0);                              /* nobody knows */
    dt_frames_lag(&f, t + 1);                          /* not before it was seen */
    LNV_CHECK(f.lagged == 0u);
    dt_frames_lag(&f, t - 20 * LNV_NS_PER_MS);
    dt_frames_lag(&f, t - 10 * LNV_NS_PER_MS);
    LNV_CHECK(f.lagged == 2u && f.lag_ns == 30 * LNV_NS_PER_MS && f.worst_lag_ns == 20 * LNV_NS_PER_MS);
    dt_frames_add(&f, t);                                      /* told twice */
    dt_frames_add(&f, t - 1000000);                            /* late news */
    LNV_CHECK_NEAR(dt_frames_per_second(&f), 120.0, 1.0);
    /* One that took three periods. */
    i = f.late;
    dt_frames_add(&f, t += 25000000);
    LNV_CHECK_EQ_U64(f.late, i + 1u);
    LNV_CHECK_EQ_INT(f.worst_ns, 25000000);
    LNV_CHECK(dt_frames_full_speed(&f));                       /* one of hundreds */

    /* A display of 120 that gives 60, as an iPhone does without the key in the Info.plist or in low power mode. */
    dt_frames_begin(&f, 120u);
    for (i = 0u; i < 200u; ++i) dt_frames_add(&f, t += 16666667);
    LNV_CHECK_NEAR(dt_frames_per_second(&f), 60.0, 0.5);
    LNV_CHECK(!dt_frames_full_speed(&f) && f.late == f.count);
    dt_frames_begin(&f, 60u);
    for (i = 0u; i < 200u; ++i) dt_frames_add(&f, t += 16666667);
    LNV_CHECK(dt_frames_full_speed(&f) && f.late == 0u);
}

/* ==== Fingers ================================================================================= */

static void test_fingers(void)
{
    static DtFingers f;
    LnvVec2 at;
    uint32_t i;
    memset(&f, 0, sizeof(f));
    LNV_CHECK_EQ_U64(dt_fingers_down(&f, 100u, lnv_vec2(1.0f, 2.0f)), 1u);
    LNV_CHECK_EQ_U64(dt_fingers_down(&f, 200u, lnv_vec2(3.0f, 4.0f)), 2u);
    LNV_CHECK_EQ_U64(dt_fingers_move(&f, 200u, lnv_vec2(5.0f, 6.0f)), 2u);
    LNV_CHECK_EQ_U64(dt_fingers_move(&f, 300u, lnv_vec2(5.0f, 6.0f)), 0u);
    LNV_CHECK_EQ_U64(f.finger[1].count, 2u);
    at = dt_finger_place(&f.finger[1], 0u);
    LNV_CHECK(at.x == 3.0f && at.y == 4.0f);
    at = dt_finger_place(&f.finger[1], 1u);
    LNV_CHECK(at.x == 5.0f && at.y == 6.0f);
    LNV_CHECK_EQ_U64(dt_fingers_up(&f, 100u, false), 1u);
    LNV_CHECK_EQ_U64(dt_fingers_up(&f, 100u, false), 0u);
    LNV_CHECK_EQ_U64(f.finger[0].count, 1u);                   /* seen until the number is used again */
    LNV_CHECK_EQ_U64(dt_fingers_down(&f, 400u, lnv_vec2(0.0f, 0.0f)), 1u);
    LNV_CHECK_EQ_U64(f.down, 2u);
    LNV_CHECK_EQ_U64(dt_fingers_down(&f, 400u, lnv_vec2(9.0f, 0.0f)), 1u);  /* its end was lost */
    LNV_CHECK_EQ_U64(f.down, 2u);
    LNV_CHECK_EQ_U64(dt_fingers_up(&f, 400u, true), 1u);
    LNV_CHECK_EQ_U64(f.cancelled, 1u);
    LNV_CHECK_EQ_U64(f.most, 2u);
    /* A long trail forgets its beginning. */
    for (i = 0u; i < DT_TRAIL + 5u; ++i) LNV_CHECK_EQ_U64(dt_fingers_move(&f, 200u, lnv_vec2((float)i, 0.0f)), 2u);
    LNV_CHECK_EQ_U64(f.finger[1].count, DT_TRAIL);
    LNV_CHECK(dt_finger_place(&f.finger[1], 0u).x == 5.0f);
    LNV_CHECK(dt_finger_place(&f.finger[1], DT_TRAIL - 1u).x == (float)(DT_TRAIL + 4u));
    /* More hands than numbers. */
    for (i = 0u; i < DT_FINGERS - 1u; ++i) LNV_CHECK(dt_fingers_down(&f, 1000u + i, lnv_vec2(0.0f, 0.0f)) != 0u);
    LNV_CHECK_EQ_U64(dt_fingers_down(&f, 2000u, lnv_vec2(0.0f, 0.0f)), 0u);
    LNV_CHECK_EQ_U64(f.most, DT_FINGERS);
}

/* ==== The pages =============================================================================== */

typedef struct Fix {
    LnvContext *ctx;
    LnvGpuDevice *dev;           /* NULL: nothing is drawn */
    LnvRender2D *r2d;
    LnvTextEngine *te;
    LnvUi *ui;
    FilesFolder folder;
    DtReport report;
    DtPages pages;
    float w, h, scale;
    LnvUiSafeInsets safe;
    int64_t now;
    uint32_t opened;
} Fix;

static void on_opened(void *user, uint32_t page) { ((Fix *)user)->opened = page; }
static const char *on_shared(void *user) { LNV_UNUSED(user); return "已经导出"; }

static void fix_frame(Fix *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += 16 * LNV_NS_PER_MS;
    fi.width = f->w;
    fi.height = f->h;
    fi.content_scale = f->scale;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void fix_size(Fix *f, float w, float h, float scale, LnvThickness safe)
{
    f->w = w;
    f->h = h;
    f->scale = scale;
    f->safe = lnv_ui_safe_insets_default();
    f->safe.safe = safe;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(f->ui, &f->safe));
    dt_pages_set_window(&f->pages, w, h, (uint32_t)(w * scale), (uint32_t)(h * scale), scale, safe);
}

static void fix_begin(Fix *f, bool draws)
{
    DtDevice d;
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    LNV_REQUIRE(files_folder_begin(&f->folder, "device_pages"));
    LNV_REQUIRE(dt_report_open(&f->report, lnv_default_allocator(), f->folder.path) == LNV_OK);
    LNV_REQUIRE(lnv_context_create(NULL, &f->ctx) == LNV_OK);
    if (draws) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
        LNV_REQUIRE(lnv_gpu_device_create(f->ctx, &gd, &f->dev) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_create(f->dev, NULL, &f->r2d) == LNV_OK);
    }
    LNV_REQUIRE(lnv_text_engine_create(f->ctx, NULL, &f->te) == LNV_OK);
    ud.render2d = f->r2d;
    ud.text = f->te;
    LNV_REQUIRE(lnv_ui_create(f->ctx, &ud, &f->ui) == LNV_OK);
    LNV_REQUIRE(dt_pages_create(f->ctx, f->ui, &f->report, &f->pages) == LNV_OK);
    f->pages.opened = on_opened;
    f->pages.share = on_shared;
    f->pages.user = f;
    memset(&d, 0, sizeof(d));
    (void)snprintf(d.model, sizeof(d.model), "%s", "iPhone18,1");
    (void)snprintf(d.system, sizeof(d.system), "%s", "iOS 26.1");
    (void)snprintf(d.gamut, sizeof(d.gamut), "%s", "P3");
    (void)snprintf(d.heat, sizeof(d.heat), "%s", "正常");
    d.pixel_w = 1206u;
    d.pixel_h = 2622u;
    d.scale = 3.0f;
    d.max_fps = 120u;
    d.headroom = 8.0f;
    dt_pages_set_device(&f->pages, &d, "Apple A19 GPU", true);
    dt_pages_set_start(&f->pages, 150 * LNV_NS_PER_MS, 312 * LNV_NS_PER_MS, 3u);
    fix_size(f, 402.0f, 874.0f, 3.0f, lnv_thickness(0.0f, 62.0f, 0.0f, 34.0f));
}

static void fix_end(Fix *f)
{
    dt_pages_destroy(&f->pages);
    lnv_ui_destroy(f->ui);
    lnv_text_engine_destroy(f->te);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    dt_report_close(&f->report);
    files_folder_end(&f->folder);
}

static LnvNode find(const Fix *f, const char *name)
{
    const LnvNode n = lnv_ui_find(f->ui, lnv_ui_root(f->ui), name);
    if (n.id == 0u) lnv_test_failf(__FILE__, __LINE__, "there is no %s", name);
    return n;
}

static void finger(Fix *f, LnvEventType type, uint64_t id, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = id;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? 0u : LNV_BUTTON_LEFT;
    ev.u.pointer.pressure = 1.0f;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static void tap(Fix *f, const char *name)
{
    const LnvRect b = lnv_node_window_bounds(f->ui, find(f, name));
    finger(f, LNV_EVENT_POINTER_DOWN, 9000u, b.x + b.w * 0.5f, b.y + b.h * 0.5f);
    fix_frame(f);
    finger(f, LNV_EVENT_POINTER_UP, 9000u, b.x + b.w * 0.5f, b.y + b.h * 0.5f);
    fix_frame(f);
}

/* Nothing is wider than the window and the things to touch are large enough, from the smallest iPhone to a third of an iPad. */
static void test_fits(void)
{
    static const struct {
        float w, h, scale;
        LnvThickness safe;
    } sizes[] = {
        {320.0f, 568.0f, 2.0f, {0.0f, 20.0f, 0.0f, 0.0f}},      {402.0f, 874.0f, 3.0f, {0.0f, 62.0f, 0.0f, 34.0f}},
        {874.0f, 402.0f, 3.0f, {62.0f, 0.0f, 62.0f, 21.0f}},    {1024.0f, 1366.0f, 2.0f, {0.0f, 24.0f, 0.0f, 20.0f}},
        {320.0f, 1366.0f, 2.0f, {0.0f, 24.0f, 0.0f, 20.0f}},
    };
    static const char *const widgets[] = {"bar", "title", "strip", "pad", "zoom", "list", "share", "log"};
    static const uint32_t page_of[] = {99u, 99u, DT_PAGE_DRAW, DT_PAGE_TOUCH, DT_PAGE_TOUCH, DT_PAGE_TOUCH, DT_PAGE_RESULT, DT_PAGE_LIFE};    /* 99: all */
    Fix f;
    uint32_t i, k, p;
    fix_begin(&f, false);
    for (i = 0u; i < LNV_ARRAY_COUNT(sizes); ++i) {
        fix_size(&f, sizes[i].w, sizes[i].h, sizes[i].scale, sizes[i].safe);
        for (p = 0u; p < DT_PAGE_COUNT; ++p) {
            dt_pages_open(&f.pages, p);
            fix_frame(&f);
            fix_frame(&f);
            for (k = 0u; k < LNV_ARRAY_COUNT(widgets); ++k) {
                const LnvRect b = lnv_node_window_bounds(f.ui, find(&f, widgets[k]));
                if (page_of[k] != p && page_of[k] != 99u) continue;
                if (b.x < sizes[i].safe.left - 0.01f || b.x + b.w > sizes[i].w - sizes[i].safe.right + 0.01f || b.w < 80.0f) {
                    lnv_test_failf(__FILE__, __LINE__, "%s at %gx%g: x %g, width %g", widgets[k], (double)sizes[i].w, (double)sizes[i].h, (double)b.x, (double)b.w);
                }
            }
            LNV_CHECK(lnv_node_window_bounds(f.ui, find(&f, "title")).y >= sizes[i].safe.top);
            {
                const LnvRect bar = lnv_node_window_bounds(f.ui, find(&f, "bar"));
                LNV_CHECK_NEAR(bar.y + bar.h, sizes[i].h - sizes[i].safe.bottom, 0.5);
            }
            for (k = 0u; k < DT_PAGE_COUNT; ++k) {                 /* two characters of 14, and the border of the button */
                char tab[8];
                (void)snprintf(tab, sizeof(tab), "tab%u", k);
                if (lnv_node_window_bounds(f.ui, find(&f, tab)).w < 30.5f) lnv_test_failf(__FILE__, __LINE__, "%s at %g is too narrow", tab, (double)sizes[i].w);
            }
        }
        dt_pages_open(&f.pages, DT_PAGE_TOUCH);
        fix_frame(&f);
        fix_frame(&f);
        LNV_CHECK(lnv_node_window_bounds(f.ui, f.pages.pad).h >= 79.9f);
        LNV_CHECK(lnv_node_window_bounds(f.ui, f.pages.zoom).h >= 60.0f);
        {
            const LnvRect list = lnv_node_window_bounds(f.ui, find(&f, "list")), bar = lnv_node_window_bounds(f.ui, find(&f, "bar"));
            const LnvRect pad = lnv_node_window_bounds(f.ui, f.pages.pad);
            if (pad.y + pad.h > list.y - 10.0f) {
                lnv_test_failf(__FILE__, __LINE__, "at %gx%g the pad ends at %g, the list begins at %g", (double)sizes[i].w, (double)sizes[i].h,
                               (double)(pad.y + pad.h), (double)list.y);
            }
            if (list.y + list.h > bar.y + 0.5f) {
                lnv_test_failf(__FILE__, __LINE__, "at %gx%g the list ends at %g, the bar begins at %g", (double)sizes[i].w, (double)sizes[i].h,
                               (double)(list.y + list.h), (double)bar.y);
            }
        }
    }
    fix_end(&f);
}

/* The page that is open is the button that looks different. Somebody who cannot see that hears it. */
static bool one_tab_selected(Fix *f, uint32_t page)
{
    uint32_t i;
    for (i = 0u; i < DT_PAGE_COUNT; ++i) {
        char name[] = "tab0";
        LnvSemanticInfo info = lnv_semantic_info_init();
        name[3] = (char)('0' + i);
        if (lnv_ui_semantic_info(f->ui, lnv_semantic_id_node(lnv_ui_find(f->ui, lnv_ui_root(f->ui), name)), &info) != LNV_OK) return false;
        if (((info.base.states & LNV_SEM_STATE_SELECTED) != 0u) != (i == page)) return false;
    }
    return true;
}

static void test_use(void)
{
    Fix f;
    LnvRect pad, zoom;
    uint32_t i;
    char *text;
    size_t len;
    const char *shown;
    fix_begin(&f, false);
    fix_frame(&f);
    LNV_CHECK_EQ_U64(f.pages.page, DT_PAGE_DEVICE);
    LNV_CHECK(!dt_pages_moves(&f.pages));
    LNV_CHECK(one_tab_selected(&f, DT_PAGE_DEVICE));

    /* Drawing: a frame each 8.3 ms for six seconds. */
    tap(&f, "tab1");
    LNV_CHECK(one_tab_selected(&f, DT_PAGE_DRAW));
    LNV_CHECK_EQ_U64(f.pages.page, DT_PAGE_DRAW);
    LNV_CHECK_EQ_U64(f.opened, DT_PAGE_DRAW);
    LNV_CHECK(dt_pages_moves(&f.pages));
    for (i = 0u; i < 720u; ++i) dt_pages_frame(&f.pages, 1000000000 + (int64_t)i * 8333333, true, 1000000000 + (int64_t)i * 8333333 - 15000000);
    fix_frame(&f);
    LNV_CHECK_EQ_U64(f.pages.frames_runs, 1u);
    LNV_CHECK(f.pages.frames_full && f.pages.frames.lagged > 600u);
    LNV_CHECK(f.pages.frames.lag_ns == (int64_t)f.pages.frames.lagged * 15000000 && f.pages.frames.worst_lag_ns == 15000000);
    shown = lnv_node_get_string(f.ui, find(&f, "frames"), LNV_PROP_TEXT, NULL);
    LNV_CHECK(shown != NULL && strstr(shown, "120.0 帧") != NULL && strstr(shown, "到了最高") != NULL);
    tap(&f, "again");
    LNV_CHECK(!f.pages.frames_done && f.pages.frames.count == 0u);
    /* A display of 120 that gets 60 is wrong on a device, unless there is a reason. */
    /* Now and then the display does not say when it was (a Mac): that one is not counted, and nothing begins again. */
    for (i = 0u; i < 400u; ++i) {
        dt_pages_frame(&f.pages, 20000000000 + (int64_t)i * 16666667, true, 0);
        if (i % 3u == 0u) dt_pages_frame(&f.pages, 20000000000 + (int64_t)i * 16666667 + 3000000, false, 0);
    }
    LNV_CHECK(f.pages.frames_done && !f.pages.frames_full && f.pages.frames.lagged == 0u);
    LNV_CHECK(f.pages.frames.count > 300u && f.pages.frames_left_out == 0u);
    /* A display that says of nearly every frame that it was not shown: they are counted by our own time, and it is written down. */
    tap(&f, "again");
    for (i = 0u; i < 400u; ++i) {
        const int64_t at = 40000000000 + (int64_t)i * 16666667;
        if (i % 100u == 99u) dt_pages_frame(&f.pages, at, false, 0);
        else dt_pages_frame_left_out(&f.pages, at);
    }
    LNV_CHECK(f.pages.frames_done && !f.pages.frames_real && f.pages.frames.count > 300u && f.pages.frames_left_out > 300u);
    fix_frame(&f);
    shown = lnv_node_get_string(f.ui, find(&f, "frames"), LNV_PROP_TEXT, NULL);
    LNV_CHECK(shown != NULL && strstr(shown, "没有上屏") != NULL);
    {
        DtDevice d;
        memset(&d, 0, sizeof(d));
        LNV_CHECK(dt_pages_excuse(&d) == NULL);
        d.hot = true;
        LNV_CHECK(dt_pages_excuse(&d) != NULL && strstr(dt_pages_excuse(&d), "热") != NULL);
        d.low_power = true;
        LNV_CHECK(strstr(dt_pages_excuse(&d), "低电量") != NULL);
        d.simulated = true;
        LNV_CHECK(strstr(dt_pages_excuse(&d), "模拟器") != NULL);
    }

    /* Two fingers on the pad, and one that the system takes away. */
    tap(&f, "tab2");
    fix_frame(&f);
    pad = lnv_node_window_bounds(f.ui, f.pages.pad);
    finger(&f, LNV_EVENT_POINTER_DOWN, 1u, pad.x + 20.0f, pad.y + 30.0f);
    finger(&f, LNV_EVENT_POINTER_DOWN, 2u, pad.x + 120.0f, pad.y + 30.0f);
    for (i = 1u; i <= 10u; ++i) {
        finger(&f, LNV_EVENT_POINTER_MOVE, 1u, pad.x + 20.0f, pad.y + 30.0f + 4.0f * (float)i);
        finger(&f, LNV_EVENT_POINTER_MOVE, 2u, pad.x + 120.0f, pad.y - 40.0f * (float)i);    /* out of the pad: it has them */
        fix_frame(&f);
    }
    LNV_CHECK_EQ_U64(f.pages.fingers.most, 2u);
    LNV_CHECK_EQ_U64(f.pages.fingers.finger[0].count, 11u);
    LNV_CHECK_EQ_U64(f.pages.fingers.finger[1].count, 11u);
    LNV_CHECK_NEAR(dt_finger_place(&f.pages.fingers.finger[0], 0u).x, 20.0, 0.1);
    LNV_CHECK_NEAR(dt_finger_place(&f.pages.fingers.finger[0], 10u).y, 70.0, 0.1);
    finger(&f, LNV_EVENT_POINTER_UP, 1u, pad.x + 20.0f, pad.y + 70.0f);
    finger(&f, LNV_EVENT_POINTER_CANCEL, 2u, pad.x + 120.0f, pad.y);
    fix_frame(&f);
    LNV_CHECK_EQ_U64(f.pages.fingers.down, 0u);
    LNV_CHECK_EQ_U64(f.pages.fingers.cancelled, 1u);

    /* Apart on the picture: about three times as far. */
    zoom = lnv_node_window_bounds(f.ui, f.pages.zoom);
    finger(&f, LNV_EVENT_POINTER_DOWN, 3u, zoom.x + zoom.w * 0.5f - 20.0f, zoom.y + zoom.h * 0.5f);
    finger(&f, LNV_EVENT_POINTER_DOWN, 4u, zoom.x + zoom.w * 0.5f + 20.0f, zoom.y + zoom.h * 0.5f);
    fix_frame(&f);
    for (i = 1u; i <= 10u; ++i) {
        finger(&f, LNV_EVENT_POINTER_MOVE, 3u, zoom.x + zoom.w * 0.5f - 20.0f - 4.0f * (float)i, zoom.y + zoom.h * 0.5f);
        finger(&f, LNV_EVENT_POINTER_MOVE, 4u, zoom.x + zoom.w * 0.5f + 20.0f + 4.0f * (float)i, zoom.y + zoom.h * 0.5f);
        fix_frame(&f);
    }
    finger(&f, LNV_EVENT_POINTER_UP, 3u, zoom.x + zoom.w * 0.5f - 60.0f, zoom.y + zoom.h * 0.5f);
    finger(&f, LNV_EVENT_POINTER_UP, 4u, zoom.x + zoom.w * 0.5f + 60.0f, zoom.y + zoom.h * 0.5f);
    fix_frame(&f);
    LNV_CHECK_EQ_U64(f.pages.pinches, 1u);
    LNV_CHECK_NEAR(f.pages.zoom_scale, 2.4, 0.6);

    /* The list goes where the finger goes. */
    {
        const LnvRect list = lnv_node_window_bounds(f.ui, find(&f, "list"));
        LnvRect rows = lnv_node_window_bounds(f.ui, find(&f, "rows"));
        const float before = rows.y;
        finger(&f, LNV_EVENT_POINTER_DOWN, 5u, list.x + 40.0f, list.y + list.h - 10.0f);
        for (i = 1u; i <= 10u; ++i) {
            finger(&f, LNV_EVENT_POINTER_MOVE, 5u, list.x + 40.0f, list.y + list.h - 10.0f - 8.0f * (float)i);
            fix_frame(&f);
        }
        finger(&f, LNV_EVENT_POINTER_UP, 5u, list.x + 40.0f, list.y);
        for (i = 0u; i < 10u; ++i) fix_frame(&f);
        rows = lnv_node_window_bounds(f.ui, find(&f, "rows"));
        LNV_CHECK(rows.y < before - 60.0f);
    }

    /* What has happened: the newest first, and only so many. */
    tap(&f, "tab4");
    for (i = 0u; i < DT_LOG_LINES + 3u; ++i) dt_pages_log(&f.pages, "事件 %u", i);
    dt_pages_done(&f.pages, DT_STEP_LEFT);
    fix_frame(&f);
    shown = lnv_node_get_string(f.ui, find(&f, "log"), LNV_PROP_TEXT, NULL);
    LNV_REQUIRE(shown != NULL);
    LNV_CHECK(strncmp(shown, "事件 16\n事件 15\n", strlen("事件 16\n事件 15\n")) == 0);
    LNV_CHECK(strstr(shown, "事件 3") != NULL && strstr(shown, "事件 2") == NULL);

    tap(&f, "tab5");
    tap(&f, "share");
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    LNV_CHECK(strstr(text, "iPhone18,1") != NULL && strstr(text, "Apple A19 GPU") != NULL);
    LNV_CHECK(strstr(text, "量帧 5 秒（屏幕给的时间）") != NULL);
    LNV_CHECK(strstr(text, "触摸：2 号被系统取消") != NULL && strstr(text, "双指缩放") != NULL);
    LNV_CHECK(strstr(text, "事件 0\n") != NULL);
    LNV_CHECK(strstr(text, "device-test.lnvl:") == NULL);      /* the layout has nothing to say */
    fix_end(&f);
}

static void type_text(Fix *f, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = f->now;
    ev.u.text.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    fix_frame(f);
}

static void press(Fix *f, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    fix_frame(f);
}

static bool says(const Fix *f, const char *path, const char *want)
{
    LnvValue v;
    return lnv_store_get(f->pages.store, path, &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.len == strlen(want) &&
           memcmp(v.u.str.ptr, want, v.u.str.len) == 0;
}

/* The page for typing knows what is right, and the report never has what was typed. */
static void test_typing(void)
{
    static const char *const field[] = {"type0", "type1", "type3", "type4", "type5"};
    static const char *const right[] = {"你好，世界", "Hello there", "a.b@c.cn", "8642", "abc123"};
    static const uint32_t index[] = {DT_FIELD_CHINESE, DT_FIELD_ENGLISH, DT_FIELD_MAIL, DT_FIELD_NUMBER, DT_FIELD_PASSWORD};
    Fix f;
    uint32_t i;
    char *text;
    size_t len;
    fix_begin(&f, false);
    fix_frame(&f);
    tap(&f, "tab3");
    fix_frame(&f);

    LNV_CHECK_OK(lnv_node_focus(f.ui, f.pages.field[DT_FIELD_CHINESE], LNV_FOCUS_PROGRAM));
    type_text(&f, "你好");
    LNV_CHECK(says(&f, "type.r0", "还没打完"));
    type_text(&f, "时节");
    LNV_CHECK(says(&f, "type.r0", "第 3 个字不一样"));
    LNV_CHECK(!f.pages.typed[DT_FIELD_CHINESE]);
    for (i = 0u; i < LNV_ARRAY_COUNT(field); ++i) {
        LNV_CHECK(lnv_node_eq(find(&f, field[i]), f.pages.field[index[i]]));
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.pages.field[index[i]], LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.pages.field[index[i]], LNV_PROP_TEXT, ""));
        type_text(&f, right[i]);
        LNV_CHECK(f.pages.typed[index[i]]);
    }
    LNV_CHECK(says(&f, "type.r5", "✓ 对"));

    LNV_CHECK_OK(lnv_node_focus(f.ui, f.pages.field[DT_FIELD_LINES], LNV_FOCUS_PROGRAM));
    type_text(&f, "第一行");
    press(&f, LNV_KEY_RETURN);
    type_text(&f, "第二行");
    LNV_CHECK(f.pages.typed[DT_FIELD_LINES]);

    LNV_CHECK_OK(lnv_node_focus(f.ui, f.pages.field[DT_FIELD_EMOJI], LNV_FOCUS_PROGRAM));
    press(&f, LNV_KEY_END);
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK(!f.pages.typed[DT_FIELD_EMOJI]);
        press(&f, LNV_KEY_BACKSPACE);
    }
    LNV_CHECK(f.pages.typed[DT_FIELD_EMOJI] && !f.pages.broken_emoji);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.pages.field[DT_FIELD_EMOJI], LNV_PROP_TEXT, "A\xF0\x9F\x98\x80\xF0\x9F\x91\x8D"));      /* the thumb without its skin */
    type_text(&f, "x");
    LNV_CHECK(f.pages.broken_emoji);

    tap(&f, "tab5");
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    LNV_CHECK(strstr(text, "打字：中文：第 3 个字不对") == NULL);      /* it was right before the field was left */
    LNV_CHECK(strstr(text, "打字：中文：对") != NULL && strstr(text, "打字：密码：对") != NULL);
    LNV_CHECK(strstr(text, "打字：删表情删出了半个") != NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(right); ++i) LNV_CHECK(strstr(text, right[i]) == NULL);
    LNV_CHECK(strstr(text, "时节") == NULL && strstr(text, "第二行") == NULL);
    fix_end(&f);
}

/* ==== The page for colours ==================================================================== */

/* What main.c does with a window, for a display that is chosen here. */
static struct {
    Fix *f;
    LnvWindowDisplayColor display;
    bool wide, never;                /* never: the window does not do what it is asked */
    uint32_t asked, wrong;
} g_colors;

static void colors_tell(void)
{
    const LnvGpuColorSpace space = !g_colors.wide || g_colors.never                    ? LNV_GPU_COLOR_SPACE_SRGB
                                   : g_colors.display.kind == LNV_DISPLAY_COLOR_HDR    ? LNV_GPU_COLOR_SPACE_SCRGB_LINEAR
                                   : g_colors.display.kind == LNV_DISPLAY_COLOR_WIDE   ? LNV_GPU_COLOR_SPACE_DISPLAY_P3
                                                                                       : LNV_GPU_COLOR_SPACE_SRGB;
    dt_color_tell(&g_colors.f->pages, &g_colors.display, space);
}

static void on_colors(void *user, bool wide)
{
    LNV_UNUSED(user);
    g_colors.wide = wide;
    g_colors.asked += 1u;
}

static void colors_begin(Fix *f, LnvDisplayColor kind, float headroom, float most)
{
    memset(&g_colors, 0, sizeof(g_colors));
    g_colors.f = f;
    g_colors.wide = true;            /* the page is opened by main.c, which does that */
    g_colors.display = lnv_window_display_color_init();
    g_colors.display.kind = kind;
    g_colors.display.headroom = headroom;
    g_colors.display.max_headroom = most;
    f->pages.colors = on_colors;
}

#if defined(LNV_DEVICE_TEST_DRAWS)
/* The pages as pictures in <build>/golden-out/device-test, with the fonts of this computer: to look at, and not empty. */
static void picture(Fix *f, const char *name)
{
    const uint32_t w = (uint32_t)(f->w * f->scale), h = (uint32_t)(f->h * f->scale);
    const size_t row = (((size_t)w * 4u) + 255u) & ~(size_t)255u;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer back = {0u};
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTextureRegion region;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    unsigned char *raw, *rgba;
    char path[900];
    uint32_t y, i, dark = 0u;
    fix_frame(f);
    fix_frame(f);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = w;
    td.height = h;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f->dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)row * h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f->dev, &bd, NULL, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(248u, 249u, 251u, 255u);
    rt.content_scale = f->scale;
    rt.time_ns = f->now;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    memset(&region, 0, sizeof(region));
    region.width = w;
    region.height = h;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &region, back, 0u, (uint32_t)row);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    raw = (unsigned char *)malloc(row * h);
    rgba = (unsigned char *)malloc((size_t)w * h * 4u);
    LNV_REQUIRE(raw != NULL && rgba != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, back, 0u, raw, (uint64_t)row * h) == LNV_OK);
    for (y = 0u; y < h; ++y) memcpy(rgba + (size_t)y * w * 4u, raw + (size_t)y * row, (size_t)w * 4u);
    for (i = 0u; i < w * h; ++i) dark += rgba[i * 4u] < 100u ? 1u : 0u;
    LNV_CHECK(dark > w * h / 400u);
    golden_prepare_out_dir("device-test");
    {
        char relative[96];
        (void)snprintf(relative, sizeof(relative), "device-test/%s.png", name);
        LNV_REQUIRE(golden_out_path(path, sizeof(path), relative));
    }
    LNV_CHECK(golden_png_write(path, rgba, w, h));
    free(raw);
    free(rgba);
    lnv_gpu_buffer_destroy(f->dev, back);
    lnv_gpu_texture_destroy(f->dev, tex);
}

static void test_pictures(void)
{
    static const char *const name[DT_PAGE_COUNT] = {"device", "draw", "touch", "typing", "system", "sound", "color", "voice", "life", "result"};
    Fix f;
    uint32_t i, k;
    char text[64];
    fix_begin(&f, true);
    dt_color_set(&f.pages, f.dev, NULL, NULL);
    colors_begin(&f, LNV_DISPLAY_COLOR_HDR, 3.0f, 8.0f);
    colors_tell();
    dt_pages_log(&f.pages, "离开");
    dt_pages_log(&f.pages, "回来，离开了 %.1f 秒", 4.2);
    dt_pages_log(&f.pages, "回来后第一帧 %.0f 毫秒", 21.0);
    dt_pages_done(&f.pages, DT_STEP_LEFT);
    for (i = 0u; i < 40u; ++i) {
        for (k = 0u; k < 2u; ++k) {
            const LnvVec2 at = lnv_vec2(60.0f + 170.0f * (float)k + 2.0f * (float)i, 180.0f - 2.0f * (float)i + (float)((i * i) % 7u));
            if (i == 0u) (void)dt_fingers_down(&f.pages.fingers, k + 1u, at);
            else (void)dt_fingers_move(&f.pages.fingers, k + 1u, at);
        }
    }
    for (i = 0u; i < 4u; ++i) {
        if (i == 1u) fix_size(&f, 874.0f, 402.0f, 2.0f, lnv_thickness(62.0f, 0.0f, 62.0f, 21.0f));
        if (i == 2u) fix_size(&f, 820.0f, 1180.0f, 2.0f, lnv_thickness(0.0f, 24.0f, 0.0f, 20.0f));
        if (i == 3u) fix_size(&f, 320.0f, 568.0f, 2.0f, lnv_thickness(0.0f, 20.0f, 0.0f, 0.0f));
        for (k = 0u; k < DT_PAGE_COUNT; ++k) {
            static const char *const size[4] = {"phone", "turned", "pad", "small"};
            dt_pages_open(&f.pages, k);
            if (k == DT_PAGE_DRAW) {
                uint32_t n;
                for (n = 0u; n < 200u; ++n) dt_pages_frame(&f.pages, 1000000000 + (int64_t)n * 8333333, true, 0);
            }
            (void)snprintf(text, sizeof(text), "%s-%u-%s", size[i], k + 1u, name[k]);
            picture(&f, text);
        }
    }
    fix_end(&f);
}
#endif

/* ==== On a computer =========================================================================== */

typedef struct DeskHost {
    DtDeskHost host;
    LnvDataOffer offer;
    uint32_t act[DT_DESK_ACT_COUNT], answers, started;
    LnvResult says;
    char file[600];
} DeskHost;

static LnvResult desk_act(void *user, uint32_t what)
{
    DeskHost *h = (DeskHost *)user;
    h->act[what] += 1u;
    return h->says;
}

static void desk_answer(void *user) { ((DeskHost *)user)->answers += 1u; }

static LnvResult desk_start(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed, void *session, uint64_t *out_drag_id)
{
    DeskHost *h = (DeskHost *)user;
    LNV_UNUSED(viewport);
    LNV_UNUSED(session);
    LNV_CHECK_EQ_U64(allowed, LNV_DRAG_ACTION_COPY);
    h->offer = *offer;
    h->started += 1u;
    *out_drag_id = h->started;
    return LNV_OK;
}

static void desk_begin(Fix *f, DeskHost *h, bool draws)
{
    LnvUiDragHost drag = lnv_ui_drag_host_default();
    fix_begin(f, draws);
    memset(h, 0, sizeof(*h));
    (void)snprintf(h->file, sizeof(h->file), "%s", files_in(&f->folder, "out 文.txt"));
    h->host.user = h;
    h->host.act = desk_act;
    h->host.answer = desk_answer;
    h->host.file = h->file;
    drag.user = h;
    drag.start = desk_start;
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(f->ui, &drag));
    dt_desk_set(&f->pages, &h->host);
    fix_size(f, 860.0f, 700.0f, 1.0f, lnv_thickness_all(0.0f));
}

static void desk_end(Fix *f, DeskHost *h)
{
    if (h->offer.release != NULL) h->offer.release(h->offer.user);
    fix_end(f);
}

/* The button is brought into view first: the page is long. */
static void click(Fix *f, const char *name)
{
    const LnvNode n = find(f, name);
    LNV_CHECK_OK(lnv_node_scroll_into_view(f->ui, n, false));
    fix_frame(f);
    fix_frame(f);
    tap(f, name);
    fix_frame(f);
}

static const char *desk_says(Fix *f, uint32_t what)
{
    char name[16];
    fix_frame(f);
    (void)snprintf(name, sizeof(name), "desk%u", what);
    return lnv_node_get_string(f->ui, find(f, name), LNV_PROP_TEXT, NULL);
}

/* What is collapsed keeps the place that it had. */
static bool node_shown(const Fix *f, LnvNode n)
{
    LnvValue v;
    for (; n.id != 0u; n = lnv_node_parent(f->ui, n)) {
        if (lnv_node_get(f->ui, n, LNV_PROP_VISIBILITY, &v) != LNV_OK || v.u.bits != LNV_PROP_VISIBILITY_VISIBLE) return false;
    }
    return true;
}

static bool is_shown(const Fix *f, const char *name) { return node_shown(f, find(f, name)); }

/* All that can be read on the page that is open. */
static void page_text(const Fix *f, LnvNode n, LnvStrBuf *out)
{
    LnvNode child;
    const LnvWidgetClassId is = lnv_node_widget(f->ui, n);
    if (!node_shown(f, n)) return;
    if (is == LNV_WIDGET_TEXT || is == LNV_WIDGET_BUTTON) LNV_CHECK_OK(lnv_strbuf_appendf(out, "%s\n", lnv_node_get_string(f->ui, n, LNV_PROP_TEXT, NULL)));
    for (child = lnv_node_first_child(f->ui, n); child.id != 0u; child = lnv_node_next_sibling(f->ui, child)) page_text(f, child, out);
}

/* A computer has other pages, and none says what to do with a phone. */
static void test_desk_pages(void)
{
    static const uint32_t here[] = {DT_PAGE_DEVICE, DT_PAGE_DRAW, DT_PAGE_TYPE, DT_PAGE_SOUND, DT_PAGE_COLOR, DT_PAGE_VOICE, DT_PAGE_DESK, DT_PAGE_RESULT};
    static const char *const not_here[] = {"手机", "刘海", "锁屏上", "横条", "来电", "弹出键盘", "“文件”App", "长按", "手指", "数字键盘", "点两下", "画一个 Z"};
    static const float sizes[][2] = {{860.0f, 700.0f}, {560.0f, 420.0f}, {1920.0f, 1080.0f}};
    Fix f;
    DeskHost h;
    uint32_t i, k, s;
    LnvStrBuf text;
    desk_begin(&f, &h, false);
    fix_frame(&f);
    lnv_strbuf_init(&text, lnv_default_allocator());
    for (i = 0u; i <= DT_PAGE_DESK; ++i) {
        char tab[8];
        const bool gone = i == DT_PAGE_TOUCH || i == DT_PAGE_SYSTEM || i == DT_PAGE_LIFE;
        (void)snprintf(tab, sizeof(tab), "tab%u", i);
        if (is_shown(&f, tab) == gone) lnv_test_failf(__FILE__, __LINE__, "%s is %s", tab, gone ? "there" : "gone");
    }
    for (s = 0u; s < LNV_ARRAY_COUNT(sizes); ++s) {
        fix_size(&f, sizes[s][0], sizes[s][1], 1.0f, lnv_thickness_all(0.0f));
        for (i = 0u; i < LNV_ARRAY_COUNT(here); ++i) {
            char tab[8], count[16];
            LnvSemanticInfo info = lnv_semantic_info_init();
            const char *shown;
            LnvRect bar;
            (void)snprintf(tab, sizeof(tab), "tab%u", here[i]);
            tap(&f, tab);
            fix_frame(&f);
            LNV_CHECK_EQ_U64(f.pages.page, here[i]);
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(find(&f, tab)), &info));
            LNV_CHECK((info.base.states & LNV_SEM_STATE_SELECTED) != 0u);
            (void)snprintf(count, sizeof(count), "%u / 8", i + 1u);
            lnv_strbuf_clear(&text);
            page_text(&f, lnv_ui_root(f.ui), &text);
            shown = lnv_strbuf_cstr(&text);
            if (strstr(shown, count) == NULL) lnv_test_failf(__FILE__, __LINE__, "%s does not say %s", tab, count);
            for (k = 0u; k < LNV_ARRAY_COUNT(not_here); ++k) {
                if (strstr(shown, not_here[k]) != NULL) lnv_test_failf(__FILE__, __LINE__, "%s says %s", tab, not_here[k]);
            }
            bar = lnv_node_window_bounds(f.ui, find(&f, "bar"));
            LNV_CHECK_NEAR(bar.y + bar.h, sizes[s][1], 0.5);
        }
    }
    lnv_strbuf_destroy(&text);
    dt_pages_open(&f.pages, DT_PAGE_ALL);
    LNV_CHECK_EQ_U64(f.pages.page, DT_PAGE_RESULT);
    desk_end(&f, &h);
}

#if defined(LNV_DEVICE_TEST_DRAWS)
/* To be looked at: the pages of a computer, and all of the long one. */
static void test_desk_pictures(void)
{
    static const uint32_t here[] = {DT_PAGE_DEVICE, DT_PAGE_DRAW, DT_PAGE_TYPE, DT_PAGE_SOUND, DT_PAGE_COLOR, DT_PAGE_VOICE, DT_PAGE_DESK, DT_PAGE_RESULT, DT_PAGE_FULL};
    Fix f;
    DeskHost h;
    uint32_t i;
    char name[32];
    desk_begin(&f, &h, true);
    dt_color_set(&f.pages, f.dev, NULL, NULL);
    dt_pages_say(&f.pages, "desk.ask", "第 1 次，共 2 次。屏幕角上那块系统的小字里，最上面几行有一个词：“Direct”或者“Composited”。是哪一个？");
    dt_desk_head(&f.pages, "自检做完了，0 处不对。现在请你来。");
    dt_desk_done(&f.pages, DT_DESK_MENU, DT_DESK_FIRST);
    dt_desk_done(&f.pages, DT_DESK_DROP, DT_DESK_FIRST);
    dt_desk_say(&f.pages, DT_DESK_DROP, "收到 %u 个，其中文件夹 %u 个，打不开的 0 个", 2u, 0u);
    for (i = 0u; i < LNV_ARRAY_COUNT(here); ++i) {
        dt_pages_open(&f.pages, here[i]);
        (void)snprintf(name, sizeof(name), "desk-%u", here[i] + 1u);
        picture(&f, name);
    }
    fix_size(&f, 860.0f, 3000.0f, 1.0f, lnv_thickness_all(0.0f));
    dt_pages_open(&f.pages, DT_PAGE_DESK);
    picture(&f, "desk-all");
    desk_end(&f, &h);
}
#endif

/* A phone has none of it. */
static void test_desk_not_on_a_phone(void)
{
    Fix f;
    fix_begin(&f, false);
    fix_frame(&f);
    LNV_CHECK(!is_shown(&f, "tab10"));
    LNV_CHECK(is_shown(&f, "tab2") && is_shown(&f, "tab4") && is_shown(&f, "tab8"));
    dt_pages_open(&f.pages, DT_PAGE_DESK);
    LNV_CHECK_EQ_U64(f.pages.page, DT_PAGE_DEVICE);
    dt_desk_look(&f.pages);
    fix_end(&f);
}

static void desk_drop(Fix *f, LnvDropPhase phase, const char *const *files, uint32_t count)
{
    static const char *const types[] = {"text/uri-list"};
    const LnvRect b = lnv_node_window_bounds(f->ui, find(f, "deskDrop"));
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = phase;
    in.position = lnv_vec2(b.x + b.w * 0.5f, b.y + b.h * 0.5f);
    in.allowed = in.proposed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 1u;
    if (phase == LNV_DROP_PHASE_DROP) {
        in.type = types[0];
        in.data = (const uint8_t *)"";
        in.files = files;
        in.file_count = count;
    }
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
    fix_frame(f);
}

static void mouse(Fix *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? 0u : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : 1u << (LNV_BUTTON_LEFT - 1u);
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    fix_frame(f);
}

static uint32_t times_in(const char *text, const char *what)
{
    uint32_t n = 0u;
    while ((text = strstr(text, what)) != NULL) {
        text += strlen(what);
        n += 1u;
    }
    return n;
}

static void test_desk_steps(void)
{
    Fix f;
    DeskHost h;
    LnvDragOutEventData end;
    LnvStrBuf list;
    LnvRect b;
    const char *files[2];
    char secret[600];
    char *text;
    size_t len;
    uint32_t i;
    desk_begin(&f, &h, false);
    dt_pages_open(&f.pages, DT_PAGE_DESK);
    fix_frame(&f);
    for (i = 0u; i < DT_DESK_COUNT; ++i) LNV_CHECK(strstr(desk_says(&f, i), "○") != NULL);

    /* Three things make the first one right, in any order; "wrong" takes the word of somebody back, not what happened. */
    dt_desk_done(&f.pages, DT_DESK_MENU, DT_DESK_FIRST);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_MENU), "还差：用键盘按了") != NULL);
    click(&f, "good0");
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_MENU), "还差：用键盘按了") != NULL);
    dt_desk_done(&f.pages, DT_DESK_MENU, DT_DESK_SECOND);
    dt_desk_done(&f.pages, DT_DESK_MENU, DT_DESK_SECOND);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_MENU), "✓  1. ") != NULL);
    click(&f, "bad0");
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_MENU), "✗  1. ") != NULL);
    click(&f, "good0");
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_MENU), "✓  1. ") != NULL);
    dt_desk_forget(&f.pages, DT_DESK_MENU);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_MENU), "○") != NULL);
    /* What has no second half takes none. */
    dt_desk_done(&f.pages, DT_DESK_DROP, DT_DESK_SECOND | DT_DESK_SEEN);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_DROP), "○") != NULL);

    /* The buttons, and one that cannot. */
    click(&f, "act0");
    click(&f, "act1");
    click(&f, "act2");
    h.says = LNV_ERR_UNSUPPORTED;
    click(&f, "act3");
    for (i = 0u; i < DT_DESK_ACT_COUNT; ++i) LNV_CHECK_EQ_U64(h.act[i], 1u);
    click(&f, "go3");
    LNV_CHECK_EQ_U64(f.pages.page, DT_PAGE_TYPE);

    /* Typed, played and heard on other pages: it is known when this one is opened again. */
    f.pages.typed[DT_FIELD_CHINESE] = f.pages.typed[DT_FIELD_ENGLISH] = f.pages.typed[DT_FIELD_EMOJI] = true;
    f.pages.sound.done[DT_SOUND_BUTTONS] = true;
    for (i = 0u; i < DT_VOICE_COUNT; ++i) f.pages.voice.done[i] = true;
    dt_pages_open(&f.pages, DT_PAGE_DESK);
    fix_frame(&f);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_TYPE), "还差") != NULL);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_PLAY), "✓") != NULL);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_HEAR), "✓") != NULL);

    /* Files come: how many, never which. One that is gone does not count. */
    LNV_CHECK_OK(lnv_node_scroll_into_view(f.ui, find(&f, "deskDrop"), false));
    fix_frame(&f);
    fix_frame(&f);
    (void)snprintf(secret, sizeof(secret), "%s", files_in(&f.folder, "secret-plan.txt"));
    LNV_REQUIRE(files_write(secret, "x", 1u));
    files[0] = secret;
    files[1] = "C:/not/there";
    desk_drop(&f, LNV_DROP_PHASE_OVER, NULL, 0u);
    desk_drop(&f, LNV_DROP_PHASE_DROP, files, 2u);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_DROP), "○") != NULL);
    files[1] = f.folder.path;
    desk_drop(&f, LNV_DROP_PHASE_OVER, NULL, 0u);
    desk_drop(&f, LNV_DROP_PHASE_DROP, files, 2u);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_DROP), "✓") != NULL);

    /* A file goes: made when it is let go, and not before. */
    LNV_CHECK_OK(lnv_node_scroll_into_view(f.ui, find(&f, "deskDrag"), false));
    fix_frame(&f);
    fix_frame(&f);
    b = lnv_node_window_bounds(f.ui, find(&f, "deskDrag"));
    mouse(&f, LNV_EVENT_POINTER_DOWN, b.x + 10.0f, b.y + 10.0f);
    mouse(&f, LNV_EVENT_POINTER_MOVE, b.x + 40.0f, b.y + 10.0f);
    mouse(&f, LNV_EVENT_POINTER_MOVE, -60.0f, 100.0f);
    fix_frame(&f);
    LNV_REQUIRE(h.started == 1u);
    LNV_REQUIRE(h.offer.type_count == 1u && h.offer.make_files != NULL);
    lnv_strbuf_init(&list, lnv_default_allocator());
    LNV_CHECK_OK(h.offer.provide(h.offer.user, h.offer.types[0], &list));
    LNV_CHECK(strncmp(lnv_strbuf_cstr(&list), "file://", 7u) == 0 && strstr(lnv_strbuf_cstr(&list), "/out%20%E6%96%87.txt") != NULL);
    LNV_CHECK(strchr(lnv_strbuf_cstr(&list), ' ') == NULL && strchr(lnv_strbuf_cstr(&list), '\\') == NULL);
    lnv_strbuf_destroy(&list);
    LNV_CHECK(!files_exists(h.file));
    LNV_CHECK_OK(h.offer.make_files(h.offer.user));
    LNV_CHECK(files_exists(h.file));
    memset(&end, 0, sizeof(end));
    end.drag_id = 1u;
    end.accepted = end.dropped = end.outside = true;
    end.action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_ui_drag_out_finished(f.ui, &end));
    fix_frame(&f);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_DRAG), "还差") != NULL);      /* it can also be seen there */

    /* The tab that is dragged: what the DockSpace says of it is enough. */
    LNV_CHECK_EQ_U64(f.pages.desk.got[DT_DESK_DOCK], 0u);

    /* Two answers, each once. */
    dt_pages_open(&f.pages, DT_PAGE_FULL);
    fix_frame(&f);
    fix_frame(&f);
    LNV_CHECK(dt_pages_moves(&f.pages));
    LNV_CHECK(!is_shown(&f, "bar"));                            /* the answers are the way back */
    tap(&f, "full1");
    LNV_CHECK_EQ_U64(h.answers, 1u);
    tap(&f, "full0");
    LNV_CHECK_EQ_U64(h.answers, 2u);
    tap(&f, "full2");
    LNV_CHECK_EQ_U64(h.answers, 2u);
    dt_pages_open(&f.pages, DT_PAGE_DESK);
    fix_frame(&f);
    LNV_CHECK(strstr(desk_says(&f, DT_DESK_FULL), "✓") != NULL);

    /* KI-2412: live-resize pacing summary appears under DT_DESK_SIZE and in the report. */
    {
        DtDeskResize rz;
        memset(&rz, 0, sizeof(rz));
        rz.steps = 24u;
        rz.frames = 25u;
        rz.avg_gap_ms = 12.5;
        rz.max_gap_ms = 18.0;
        rz.wait_ms = 0.05;
        rz.layout_ms = 1.20;
        rz.next_ms = 0.45;
        rz.draw_ms = 0.35;
        rz.sched_ms = 0.40;
        rz.present_ms = 0.50;
        dt_desk_resize_tell(&f.pages, &rz);
        fix_frame(&f);
        LNV_CHECK(says(&f, "desk.n7",
                       "共 24 步（80.0 步/秒），间隔平均 12.5、最长 18.0 毫秒；25 帧每帧：等显示 0.05、布局 1.20、拿画布 0.45、画 0.35、等调度 0.40、呈交 0.50 毫秒"));
    }

    text = read_text(lnv_strbuf_cstr(&f.report.path), &len);
    LNV_REQUIRE(text != NULL);
    LNV_CHECK(strstr(text, "改大小：共 24 步（80.0 步/秒）") != NULL);
    LNV_CHECK(strstr(text, "能拖文件进来时：Composited；关掉以后：Direct") != NULL);
    LNV_CHECK(strstr(text, "收到 2 个，其中文件夹 1 个，打不开的 0 个") != NULL);
    LNV_CHECK(strstr(text, "全屏：做不了：LNV_ERR_UNSUPPORTED") != NULL);
    LNV_CHECK(strstr(text, "secret") == NULL);
    LNV_CHECK_EQ_U64(times_in(text, "菜单：用键盘按了"), 1u);
    LNV_CHECK_EQ_U64(times_in(text, "菜单：看起来对"), 2u);           /* before "wrong", and after it */
    desk_end(&f, &h);
}

/* The report goes to other people. */
static void check_same(const char *is, const char *want)
{
    if (strcmp(is, want) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\", not \"%s\"", is, want);
}

static void test_clean(void)
{
    char line[256];
    FilesFolder folder;
    DtReport r;
    const char *text;
    size_t len;
    static const char *const same[] = {"macOS 26.7.3 Apple M4", "3 个，其中 1 个 /", "https://example.org/home", "", "bo"};
    uint32_t i;
    dt_report_hide(NULL);
    dt_report_hide("");
    dt_report_hide("D:\\Homes\\bo bby");
    dt_report_hide("mac");
    dt_report_hide("张三");
    dt_report_hide("Bobby's Mac mini");
    for (i = 0u; i < LNV_ARRAY_COUNT(same); ++i) {
        (void)snprintf(line, sizeof(line), "%s", same[i]);
        dt_report_clean(line);
        check_same(line, same[i]);
    }
    (void)snprintf(line, sizeof(line), "%s", "mac: bobby's mac MINI, Mac, macmini，张三的文件");
    dt_report_clean(line);
    check_same(line, "***: ***, ***, macmini，***的文件");
    /* In the report, too, and also where the line is cut. */
    LNV_REQUIRE(files_folder_begin(&folder, "device_test"));
    LNV_REQUIRE(dt_report_open(&r, lnv_default_allocator(), folder.path) == LNV_OK);
    memset(line, 'x', 240u);
    (void)snprintf(line + 240u, sizeof(line) - 240u, " ");
    dt_report_line(&r, "%s%.155s Bobby's Mac mini", line, line);
    text = read_text(lnv_strbuf_cstr(&r.path), &len);
    LNV_CHECK(strstr(text, "xxx ***") != NULL && strstr(text, "Bob") == NULL);
    dt_report_close(&r);
    files_folder_end(&folder);
    (void)snprintf(line, sizeof(line), "%s", "cannot open /Users/someone else/a b.txt: no");
    dt_report_clean(line);
    check_same(line, "cannot open ***");
    (void)snprintf(line, sizeof(line), "%s", "d:\\homes\\bo bby\\x and /Volumes/USB/1");
    dt_report_clean(line);
    check_same(line, "***\\x and ***");
}

/* ==== The page for the system ================================================================= */

typedef struct HostClip {
    uint8_t data[2048];
    size_t size;
    char type[32];
} HostClip;

static LnvResult host_set_data(void *user, const LnvClipboardItem *items, uint32_t count)
{
    HostClip *c = (HostClip *)user;
    if (count == 0u || items[0].size > sizeof(c->data)) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(c->data, items[0].data, items[0].size);
    c->size = items[0].size;
    (void)snprintf(c->type, sizeof(c->type), "%s", items[0].mime_type);
    return LNV_OK;
}

static LnvResult host_get_data(void *user, const char *type, const LnvAllocator *a, size_t most, uint8_t **out, size_t *size)
{
    HostClip *c = (HostClip *)user;
    if (strcmp(type, c->type) != 0) return LNV_ERR_NOT_FOUND;
    if (c->size > most) return LNV_ERR_LIMIT_EXCEEDED;
    *out = (uint8_t *)lnv_alloc(a, c->size, 1u);
    if (*out == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(*out, c->data, c->size);
    *size = c->size;
    return LNV_OK;
}

static void choose(DtPages *p, DtAction action, const char *path)
{
    LnvEvent ev;
    const char *paths[1] = {path};
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_FILE_DIALOG;
    ev.u.dialog.request_id = (uint64_t)action + 1u;
    ev.u.dialog.paths = path != NULL ? paths : NULL;
    ev.u.dialog.path_count = path != NULL ? 1u : 0u;
    p->sys.asked = ev.u.dialog.request_id;               /* the host has no dialog of its own */
    dt_system_event(p, &ev);
    LNV_CHECK_EQ_U64(p->sys.asked, 0u);
}

static void test_system(void)
{
    Fix f;
    HostClip clip;
    LnvPlatformHostServices hs;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *platform = NULL;
    LnvEvent ev;
    char keep[600], file[600];
    char *text;
    size_t len;
    uint32_t i;
    memset(&clip, 0, sizeof(clip));
    memset(&hs, 0, sizeof(hs));
    fix_begin(&f, false);
    LNV_CHECK(!dt_system_said(&f.pages, DT_ACTION_COPY, "x"));
    dt_system_do(&f.pages, DT_ACTION_COPY);                                  /* nobody there yet */
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_COPY, "UNSUPPORTED"));

    hs.size = (uint32_t)sizeof(hs);
    hs.user = &clip;
    hs.set_clipboard_data = host_set_data;
    hs.get_clipboard_data = host_get_data;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(f.ctx, &pd, &platform) == LNV_OK);
    (void)snprintf(keep, sizeof(keep), "%s", files_in(&f.folder, "last-file"));
    (void)snprintf(file, sizeof(file), "%s", files_in(&f.folder, "private name.txt"));
    dt_system_set(&f.pages, platform, NULL, keep);
    dt_pages_open(&f.pages, DT_PAGE_SYSTEM);

    /* Every button answers, and with nothing worse than that it cannot be done here. */
    for (i = 0u; i < DT_ACTION_COUNT; ++i) {
        char name[16];
        (void)snprintf(name, sizeof(name), "sys%u", (unsigned)i);
        (void)find(&f, name);
        dt_system_do(&f.pages, i);
        LNV_CHECK(!dt_system_said(&f.pages, i, "不对"));
    }
    while (lnv_platform_poll_event(platform, &ev)) { }
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_IMAGE, "读回来的一样"));
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_AGAIN, "还没有打开过文件"));

    choose(&f.pages, DT_ACTION_SAVE, file);
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_SAVE, "长的一样，再存短的一样"));
    LNV_CHECK(!files_exists(keep));
    choose(&f.pages, DT_ACTION_OPEN, file);
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_OPEN, "和系统说的一样"));
    dt_system_do(&f.pages, DT_ACTION_AGAIN);
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_AGAIN, "和系统说的一样"));
    choose(&f.pages, DT_ACTION_OPEN, NULL);
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_OPEN, "没有选"));
    LNV_REQUIRE(files_remove(file));
    dt_system_do(&f.pages, DT_ACTION_AGAIN);
    LNV_CHECK(dt_system_said(&f.pages, DT_ACTION_AGAIN, "NOT_FOUND"));

    /* Neither the name of a file nor what was copied is anybody else's business. */
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    LNV_CHECK(strstr(text, "private name") == NULL && strstr(text, "8642") == NULL && strstr(text, "系统：存文件：") != NULL);
    dt_system_set(&f.pages, NULL, NULL, NULL);
    lnv_platform_destroy(platform);
    fix_end(&f);
}

/* ==== Sound ================================================================================== */

static void test_music(void)
{
    const LnvAllocator *a = lnv_default_allocator();
    const uint32_t count = DT_MUSIC_RATE * DT_MUSIC_SECONDS;
    uint8_t *wav = (uint8_t *)lnv_alloc(a, DT_MUSIC_BYTES, 16u);
    float *work = (float *)lnv_alloc(a, (size_t)count * sizeof(float), 16u);
    LnvContext *ctx = NULL;
    LnvMediaSource *source = NULL;
    double sum = 0.0;
    int32_t most = 0, step = 0, seam;
    uint32_t i;
    LNV_REQUIRE(wav != NULL && work != NULL);
    dt_music_make(wav, work);
    for (i = 0u; i < count; ++i) {
        const int32_t v = (int16_t)(uint16_t)(wav[44u + i * 2u] | wav[45u + i * 2u] << 8u);
        const int32_t b = i == 0u ? v : (int16_t)(uint16_t)(wav[42u + i * 2u] | wav[43u + i * 2u] << 8u);
        if (abs(v) > most) most = abs(v);
        if (abs(v - b) > step) step = abs(v - b);
        sum += (double)v;
    }
    LNV_CHECK(most > 9000 && most < 32767);              /* to be heard, and nothing cut off */
    LNV_CHECK(fabs(sum / count) < 20.0);
    seam = (int16_t)(uint16_t)(wav[44] | wav[45] << 8u) - (int16_t)(uint16_t)(wav[DT_MUSIC_BYTES - 2u] | wav[DT_MUSIC_BYTES - 1u] << 8u);
    LNV_CHECK(abs(seam) <= step);        /* the end fits the beginning */

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_media_source_open_memory(ctx, wav, DT_MUSIC_BYTES, NULL, &source));
    if (source != NULL) {
        LnvMediaAudioTrackInfo info;
        memset(&info, 0, sizeof(info));
        LNV_CHECK_OK(lnv_media_source_audio_track_info(source, 0u, &info));
        LNV_CHECK_EQ_INT(info.duration_ns, DT_MUSIC_SECONDS * LNV_NS_PER_SEC);
    }
    lnv_media_source_destroy(source);
    lnv_context_destroy(ctx);
    lnv_free(a, work, (size_t)count * sizeof(float), 16u);
    lnv_free(a, wav, DT_MUSIC_BYTES, 16u);
}

/* Has it gone on while nobody looked? `stops`: after so many seconds; `gone`: how long. */
static bool away(double gone, double stops, double starts_at, bool *good)
{
    DtAway w;
    double t;
    memset(&w, 0, sizeof(w));
    dt_away_begin(&w, 0, (int64_t)(starts_at * 1e9));
    for (t = 0.25; t < gone; t += 0.25) {
        dt_away_look(&w, t <= stops ? (int64_t)(fmod(starts_at + t, 48.0) * 1e9) : -1, 48 * LNV_NS_PER_SEC);
    }
    return dt_away_end(&w, (int64_t)(gone * 1e9), good);
}

static void test_away(void)
{
    DtAway none;
    bool good = false;
    memset(&none, 0, sizeof(none));
    LNV_CHECK(!dt_away_end(&none, 9 * LNV_NS_PER_SEC, &good));
    LNV_CHECK(away(10.0, 99.0, 3.0, &good) && good);
    LNV_CHECK(away(10.0, 99.0, 44.0, &good) && good);    /* over the end, and from the beginning again */
    LNV_CHECK(away(60.0, 99.0, 1.0, &good) && good);
    LNV_CHECK(away(10.0, 5.0, 3.0, &good) && !good);
    LNV_CHECK(away(10.0, 0.0, 3.0, &good) && !good);
    LNV_CHECK(!away(3.0, 99.0, 3.0, &good));             /* too short to tell */
    /* The bar on the lock screen is pulled 20 s further, and back to the beginning: that has not been listened to. */
    memset(&none, 0, sizeof(none));
    dt_away_jump(&none, 7 * LNV_NS_PER_SEC);
    LNV_CHECK(!none.on);
    dt_away_begin(&none, 0, 10 * LNV_NS_PER_SEC);
    dt_away_look(&none, 14 * LNV_NS_PER_SEC, 48 * LNV_NS_PER_SEC);
    dt_away_jump(&none, 34 * LNV_NS_PER_SEC);
    dt_away_look(&none, 35 * LNV_NS_PER_SEC, 48 * LNV_NS_PER_SEC);
    dt_away_jump(&none, 0);
    dt_away_look(&none, LNV_NS_PER_SEC, 48 * LNV_NS_PER_SEC);
    LNV_CHECK(none.heard_ns == 6 * LNV_NS_PER_SEC);
    LNV_CHECK(dt_away_end(&none, 18 * LNV_NS_PER_SEC, &good) && !good);
}

/* A film of 60 pictures a second, one of them in each frame, and what an onlooker says of it. */
static void film_run(DtFilm *f, uint64_t *frame, uint32_t from, uint32_t count, uint32_t step, uint32_t held)
{
    uint32_t i, k;
    for (i = 0u; i < count; ++i) {
        for (k = 0u; k < held; ++k) {
            const int64_t at = (int64_t)((from + i * step) % 120u) * LNV_NS_PER_SEC / 60;
            *frame += 1u;
            dt_film_drawn(f, *frame, at + 3000);                             /* the file has not quite the same times */
            dt_film_shown(f, *frame, (int64_t)*frame * LNV_NS_PER_SEC / (int64_t)(60u * held));
        }
    }
}

static void test_film(void)
{
    DtFilm f;
    uint64_t frame = 0u;
    dt_film_begin(&f, 120u, 60u);
    LNV_CHECK(!dt_film_whole(&f));                                           /* nothing to see */
    film_run(&f, &frame, 100u, 100u, 1u, 1u);                                /* over the end of the film: the first one comes after the last */
    LNV_CHECK(f.steps == 99u && f.missed == 0u && f.longest_ns < 17 * LNV_NS_PER_MS && dt_film_whole(&f));
    dt_film_begin(&f, 120u, 60u);
    film_run(&f, &frame, 0u, 100u, 1u, 2u);                                  /* the display is faster: the same picture twice */
    LNV_CHECK(f.steps == 99u && f.missed == 0u && f.longest_ns < 17 * LNV_NS_PER_MS && dt_film_whole(&f));
    dt_film_begin(&f, 120u, 60u);
    film_run(&f, &frame, 0u, 100u, 2u, 1u);                                  /* every other one: that is what 30 look like */
    LNV_CHECK(f.steps == 99u && f.missed == 99u && !dt_film_whole(&f));
    dt_film_begin(&f, 120u, 60u);
    film_run(&f, &frame, 0u, 50u, 1u, 1u);
    dt_film_drawn(&f, frame + 1u, 50 * LNV_NS_PER_SEC / 60);                 /* the display never says that it has used this one */
    dt_film_drawn(&f, frame + 2u, 51 * LNV_NS_PER_SEC / 60);
    dt_film_shown(&f, frame + 2u, (int64_t)(frame + 2u) * LNV_NS_PER_SEC / 60);
    LNV_CHECK(f.steps == 50u && f.missed == 1u && f.longest_ns > 33 * LNV_NS_PER_MS);
    dt_film_shown(&f, frame + 1u, 0);                                        /* or says it late */
    dt_film_shown(&f, 77777u, 0);                                            /* a frame without the film */
    LNV_CHECK_EQ_U64(f.steps, 50u);
    /* It stops for a while: that is not a picture that comes late. */
    dt_film_begin(&f, 120u, 60u);
    film_run(&f, &frame, 0u, 10u, 1u, 1u);
    dt_film_drawn(&f, frame + 1u, 10 * LNV_NS_PER_SEC / 60);
    dt_film_rest(&f);
    dt_film_shown(&f, frame + 1u, 0);
    frame += 600u;
    film_run(&f, &frame, 40u, 10u, 1u, 1u);
    LNV_CHECK(f.steps == 18u && f.missed == 0u && f.longest_ns < 17 * LNV_NS_PER_MS);
    LNV_CHECK(!dt_film_whole(&f));                                           /* and that is too little to say anything */
    /* Four looks at most, and the first good one is enough. */
    LNV_CHECK(dt_film_again(&f, 0u) && f.steps == 0u && f.pictures == 120u && f.fps == 60u);
    LNV_CHECK(!dt_film_again(&f, DT_FILM_LOOKS - 1u));
    film_run(&f, &frame, 0u, 100u, 1u, 1u);
    LNV_CHECK(!dt_film_again(&f, 0u) && f.steps == 99u);
}

static LnvResult no_film(const char *path)
{
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

/* Where nothing can be heard or recorded, it says so, and nothing that happens to a phone does any harm. */
static void test_sound(void)
{
    static const LnvEventType type[] = {LNV_EVENT_DID_ENTER_BACKGROUND, LNV_EVENT_AUDIO_INTERRUPTION, LNV_EVENT_AUDIO_ROUTE_CHANGED,
                                        LNV_EVENT_MEDIA_CONTROL, LNV_EVENT_WILL_ENTER_FOREGROUND};
    Fix f;
    char *text;
    size_t len;
    uint32_t i;
    fix_begin(&f, false);
    dt_pages_open(&f.pages, DT_PAGE_SOUND);
    dt_sound_music(&f.pages);
    dt_sound_film(&f.pages);
    LNV_CHECK(!f.pages.sound.music_on && !f.pages.sound.making);
    dt_sound_set(&f.pages, NULL, NULL, NULL, files_in(&f.folder, "film.mp4"), no_film);
    dt_sound_film(&f.pages);                                                 /* without a platform: a film without sound */
    LNV_REQUIRE(f.pages.sound.making && f.pages.sound.film_thread != NULL);
    for (i = 0u; i < 2000u && f.pages.sound.making; ++i) {
        fix_frame(&f);
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    LNV_CHECK(!f.pages.sound.making && f.pages.sound.film == NULL && !dt_sound_frame(&f.pages, 1u, 0));
    LNV_CHECK_EQ_INT(f.pages.sound.film_result, LNV_ERR_UNSUPPORTED);
    for (i = 0u; i < LNV_ARRAY_COUNT(type); ++i) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = type[i];
        ev.timestamp_ns = (int64_t)i * 10 * LNV_NS_PER_SEC;
        if (type[i] == LNV_EVENT_AUDIO_ROUTE_CHANGED) ev.u.audio_route.reason = LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE;
        if (type[i] == LNV_EVENT_MEDIA_CONTROL) ev.u.media_control.cmd = LNV_MEDIA_CMD_PLAY;
        dt_sound_event(&f.pages, &ev);
        dt_sound_tick(&f.pages, ev.timestamp_ns);
    }
    for (i = 0u; i < DT_SOUND_DONE_COUNT; ++i) LNV_CHECK(!f.pages.sound.done[i]);
    for (i = 0u; i < 5u; ++i) dt_sound_louder(&f.pages);
    LNV_CHECK_NEAR(f.pages.sound.loud, 0.15f, 1e-6f);                        /* and it begins again */
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    LNV_CHECK(strstr(text, "短片不行：LNV_ERR_UNSUPPORTED") != NULL && strstr(text, "做到") == NULL);
    fix_end(&f);
}

/* The self-test makes no noise, whoever sleeps next to it; whoever presses a button hears what it does. */
static void test_hushed(void)
{
    static const char *const button[] = {"music", "louder", "filmButton"};
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(button); ++i) {
        Fix f;
        fix_begin(&f, false);
        dt_pages_open(&f.pages, DT_PAGE_SOUND);
        fix_frame(&f);
        LNV_CHECK_NEAR(dt_sound_volume(&f.pages), 0.15f, 1e-6f);
        dt_sound_hush(&f.pages);
        dt_sound_music(&f.pages);                                                /* as the steps do */
        dt_sound_film(&f.pages);
        LNV_CHECK_NEAR(dt_sound_volume(&f.pages), 0.0f, 0.0f);
        tap(&f, button[i]);
        LNV_CHECK(dt_sound_volume(&f.pages) >= 0.15f);
        fix_end(&f);
    }
}

/* ==== The page for those who listen =========================================================== */

static bool somebody_listens(void) { return true; }

/* Everything that a screen reader stops at has a name, on every page. */
static void test_all_is_heard(void)
{
    Fix f;
    LnvA11yTree_ tree;
    LnvStrBuf text;
    uint32_t page, i, n;
    fix_begin(&f, false);
    lnv_a11y_tree_init_(&tree, f.ui, lnv_default_allocator(), NULL, NULL);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, lnv_a11y_observe_, &tree));
    lnv_strbuf_init(&text, lnv_default_allocator());
    for (page = 0u; page < DT_PAGE_COUNT; ++page) {
        const LnvA11yStop_ *stops;
        LnvA11yNews_ news;
        uint32_t headings = 0u;
        dt_pages_open(&f.pages, page);
        for (i = 0u; i < 3u; ++i) fix_frame(&f);
        (void)lnv_a11y_news_(&tree, 0, &news);
        stops = lnv_a11y_stops_(&tree, &n);
        LNV_CHECK(n >= 12u);
        for (i = 0u; i < n; ++i) {
            LnvA11yNode_ node;
            lnv_strbuf_clear(&text);
            LNV_CHECK_OK(lnv_a11y_read_(f.ui, stops[i].id, &text, &node));
            if (node.level != 0u) ++headings;
            if (node.name[0] == '\0') {
                const char *name = lnv_node_name(f.ui, stops[i].id.node);
                lnv_test_failf(__FILE__, __LINE__, "page %u: \"%s\" (role %u) has no name", (unsigned)page, name != NULL ? name : "", (unsigned)node.role);
            }
        }
        LNV_CHECK(headings == (page == DT_PAGE_VOICE ? 6u : 1u));
    }
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, NULL, NULL));
    lnv_a11y_tree_destroy_(&tree);
    lnv_strbuf_destroy(&text);
    fix_end(&f);
}

static void do_it(Fix *f, const char *name, uint32_t action, const LnvValue *arg)
{
    if (lnv_ui_semantic_action_ex(f->ui, lnv_semantic_id_node(find(f, name)), action, arg) != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "%s: not done", name);
    fix_frame(f);
}

/* From row to row until it is there, as a swipe does it, and then tap twice. */
static void choose_song(Fix *f, const char *name)
{
    LnvA11yTree_ tree;
    LnvStrBuf text;
    uint32_t tries, i, n = 0u;
    bool found = false;
    lnv_a11y_tree_init_(&tree, f->ui, lnv_default_allocator(), NULL, NULL);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, lnv_a11y_observe_, &tree));
    lnv_strbuf_init(&text, lnv_default_allocator());
    for (tries = 0u; tries < 400u && !found; ++tries) {
        const LnvA11yStop_ *stops = lnv_a11y_stops_(&tree, &n);
        LnvA11yNews_ news;
        uint32_t last = 0u;
        for (i = 0u; i < n && !found; ++i) {
            LnvA11yNode_ node;
            lnv_strbuf_clear(&text);
            if (lnv_a11y_read_(f->ui, stops[i].id, &text, &node) != LNV_OK || node.role != LNV_ROLE_LIST_ITEM) continue;
            last = stops[i].number;
            found = strcmp(node.name, name) == 0;
            if (found) LNV_CHECK_OK(lnv_ui_semantic_action_ex(f->ui, node.id, (node.actions & LNV_SEM_ACTION_CLICK) != 0u ? LNV_SEM_ACTION_CLICK : LNV_SEM_ACTION_SELECT, NULL));
        }
        lnv_a11y_reached_(&tree, last);
        fix_frame(f);
        (void)lnv_a11y_news_(&tree, 0, &news);
    }
    if (!found) lnv_test_failf(__FILE__, __LINE__, "%s never comes", name);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, NULL, NULL));
    lnv_a11y_tree_destroy_(&tree);
    lnv_strbuf_destroy(&text);
}

static bool g_listening;
static bool maybe_listens(void) { return g_listening; }

/* Who has not turned VoiceOver on has not tried it: the page says so before anything else, and nothing is ticked off. */
static void test_voice_off(void)
{
    Fix f;
    char *text;
    const char *at;
    size_t len;
    uint32_t i;
    fix_begin(&f, false);
    dt_pages_open(&f.pages, DT_PAGE_VOICE);
    g_listening = false;
    dt_voice_set(&f.pages, maybe_listens);
    fix_frame(&f);
    LNV_CHECK(says(&f, "hear.on", "读屏还没有打开，先打开再做。") && says(&f, "hear.off", "1"));
    for (i = 0u; i < 2u; ++i) do_it(&f, "lamp", LNV_SEM_ACTION_CLICK, NULL);
    do_it(&f, "lamp", LNV_SEM_ACTION_CLICK, NULL);
    LNV_CHECK(!f.pages.voice.done[DT_VOICE_LAMP]);
    LNV_CHECK(says(&f, "hear.t0", "1. 把“灯”打开"));
    dt_voice_look(&f.pages);
    LNV_CHECK(says(&f, "hear.off", "1"));
    g_listening = true;                                                      /* with the button at the side */
    LNV_CHECK(says(&f, "hear.off", "1"));
    dt_voice_look(&f.pages);
    LNV_CHECK(says(&f, "hear.on", "读屏开着，可以做了。") && says(&f, "hear.off", ""));
    do_it(&f, "lamp", LNV_SEM_ACTION_CLICK, NULL);
    do_it(&f, "lamp", LNV_SEM_ACTION_CLICK, NULL);
    LNV_CHECK(f.pages.voice.done[DT_VOICE_LAMP]);
    LNV_CHECK(says(&f, "hear.t0", "1. 把“灯”打开：做到了"));
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    at = strstr(text, "读屏：把“灯”打开：做了，可是读屏没有开，不算");
    LNV_REQUIRE(at != NULL);
    LNV_CHECK(strstr(strstr(at, "不算") + 1, "不算") == NULL);               /* one line, however often it is done */
    LNV_CHECK(strstr(text, "读屏：把“灯”打开：做到了（读屏开着）") != NULL);
    g_listening = false;
    dt_pages_open(&f.pages, DT_PAGE_DEVICE);                                 /* nobody looks at the page */
    dt_voice_look(&f.pages);
    LNV_CHECK(says(&f, "hear.off", ""));
    fix_end(&f);
}

static void test_voice(void)
{
    Fix f;
    char *text;
    size_t len;
    LnvValue shown, value;
    uint32_t i;
    fix_begin(&f, false);
    dt_pages_open(&f.pages, DT_PAGE_VOICE);
    fix_frame(&f);
    dt_voice_set(&f.pages, somebody_listens);
    do_it(&f, "lamp", LNV_SEM_ACTION_CLICK, NULL);
    LNV_CHECK(f.pages.voice.done[DT_VOICE_LAMP]);
    for (i = 0u; i < 3u; ++i) do_it(&f, "bright", LNV_SEM_ACTION_INCREMENT, NULL);
    LNV_CHECK(!f.pages.voice.done[DT_VOICE_BRIGHT]);
    do_it(&f, "bright", LNV_SEM_ACTION_INCREMENT, NULL);
    LNV_CHECK(f.pages.voice.done[DT_VOICE_BRIGHT]);
    choose_song(&f, "第 29 首");
    LNV_CHECK(!f.pages.voice.done[DT_VOICE_SONG]);
    choose_song(&f, "第 30 首");
    LNV_CHECK(f.pages.voice.done[DT_VOICE_SONG]);
    value = lnv_value_string("Secret", 6u);
    do_it(&f, "name", LNV_SEM_ACTION_SET_VALUE, &value);
    LNV_CHECK(!f.pages.voice.done[DT_VOICE_NAME]);
    value = lnv_value_string("Hello", 5u);
    do_it(&f, "name", LNV_SEM_ACTION_SET_VALUE, &value);
    LNV_CHECK(f.pages.voice.done[DT_VOICE_NAME]);
    do_it(&f, "openDialog", LNV_SEM_ACTION_CLICK, NULL);
    LNV_CHECK(!f.pages.voice.done[DT_VOICE_DIALOG]);
    lnv_dialog_close(f.ui, f.pages.voice.dialog, 0);
    for (i = 0u; i < 60u; ++i) fix_frame(&f);
    LNV_CHECK(f.pages.voice.done[DT_VOICE_DIALOG]);
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    LNV_CHECK(strstr(text, "读屏：把“灯”打开：做到了（读屏开着）") != NULL && strstr(text, "Secret") == NULL && strstr(text, "Hello") == NULL);
    LNV_CHECK_OK(lnv_store_get(f.pages.store, "hear.t4", &shown));
    LNV_CHECK(shown.type == LNV_VALUE_STRING && shown.u.str.len > 9u && memcmp(shown.u.str.ptr + shown.u.str.len - 9u, "做到了", 9u) == 0);
    fix_end(&f);
}

/* What the reader of a system does, with what is common to all of them. As there, it gets no answer during an update. */
static struct {
    Fix *f;
    LnvA11yTree_ tree;
    LnvStrBuf text;
    uint32_t wrong, shots;
    uint32_t plain;                                            /* 1: the field of the system is there; 2: it has been */
    uint32_t kinds;                                            /* how often the two were compared */
} g_reads;

static uint32_t read_named(const char *name, uint32_t *places, uint32_t *nameless)
{
    uint32_t i, n = 0u, found = 0u;
    const LnvA11yStop_ *stops = lnv_a11y_stops_(&g_reads.tree, &n);
    for (i = 0u; i < n; ++i) {
        LnvA11yNode_ node;
        LnvSemanticInfo holder = lnv_semantic_info_init();
        lnv_strbuf_clear(&g_reads.text);
        if (lnv_a11y_read_(g_reads.f->ui, stops[i].id, &g_reads.text, &node) != LNV_OK) continue;
        *places += 1u;
        if (node.name[0] == '\0') *nameless += 1u;
        if (found == 0u && name != NULL && strcmp(node.name, name) == 0) found = stops[i].number;
        if (found == 0u && name != NULL && !lnv_semantic_id_is_null(stops[i].holder) &&
            lnv_ui_semantic_info(g_reads.f->ui, stops[i].holder, &holder) == LNV_OK && holder.base.name != NULL && strcmp(holder.base.name, name) == 0) {
            found = lnv_a11y_number_(&g_reads.tree.ids, stops[i].holder);
        }
    }
    return found;
}

static LnvResult reads_hear(const LnvPlatformWindow *window, uint32_t what, const char *name, uint32_t *out_places, uint32_t *out_nameless)
{
    LnvUi *ui = g_reads.f->ui;
    uint32_t places = 0u, nameless = 0u, page = 0u, pages = 0u;
    const uint32_t number = read_named(name, &places, &nameless);
    const LnvSemanticId id = lnv_a11y_id_(&g_reads.tree.ids, number);
    LnvA11yNode_ node;
    LNV_UNUSED(window);
    if (out_places != NULL) *out_places = places;
    if (out_nameless != NULL) *out_nameless = nameless;
    if (what == DT_HEAR_ALL) return LNV_OK;
    if (what == DT_HEAR_BACK) {
        if (!lnv_dialog_is_open(ui, g_reads.f->pages.voice.dialog)) return LNV_ERR_PRECONDITION;
        lnv_dialog_close(ui, g_reads.f->pages.voice.dialog, 0);
        return LNV_OK;
    }
    if (number == 0u) return LNV_ERR_NOT_FOUND;
    if (what == DT_HEAR_KIND) {
        LNV_CHECK_EQ_U64(g_reads.plain, 1u);
        LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id == id.node.id ? 1u : 0u, g_reads.kinds);        /* first the one, then the other */
        g_reads.kinds += 1u;
        return LNV_OK;
    }
    if (what == DT_HEAR_EDITED) return lnv_ui_focused(ui).id == id.node.id ? LNV_OK : LNV_ERR_PRECONDITION;
    if (what == DT_HEAR_PAGE) return lnv_a11y_scroll_(&g_reads.tree, number, 0, 1, &page, &pages) ? LNV_OK : LNV_ERR_PRECONDITION;
    lnv_strbuf_clear(&g_reads.text);
    LNV_CHECK_OK(lnv_a11y_read_(ui, id, &g_reads.text, &node));
    return lnv_ui_semantic_action_ex(ui, id, what == DT_HEAR_MORE ? LNV_SEM_ACTION_INCREMENT
                                                                  : (node.actions & LNV_SEM_ACTION_CLICK) != 0u ? LNV_SEM_ACTION_CLICK : LNV_SEM_ACTION_SELECT, NULL);
}

static LnvResult reads_type(DtTypeWhat what, const char *text, LnvVec2 at)
{
    LNV_UNUSED(at);
    if (what != DT_TYPE_INSERT) return LNV_ERR_UNSUPPORTED;
    type_text(g_reads.f, text);
    return LNV_OK;
}

static LnvResult reads_plain(const LnvPlatformWindow *window)
{
    LNV_UNUSED(window);
    LNV_CHECK_EQ_U64(g_reads.plain, 0u);
    g_reads.plain = 1u;
    return LNV_OK;
}
static void reads_plain_end(void)
{
    LNV_CHECK_EQ_U64(g_reads.plain, 1u);
    g_reads.plain = 2u;
}

static void reads_expect(bool good, const char *what)
{
    if (good) return;
    g_reads.wrong += 1u;
    lnv_test_failf(__FILE__, __LINE__, "self-test: %s", what);
}

/* The steps of --self-test for that page: in a simulator it takes an hour to see that one is wrong. */
static void test_voice_steps(void)
{
    static const DtReader reader = {reads_hear, reads_type, reads_plain, reads_plain_end};
    Fix f;
    uint32_t step = 0u, waited = 0u, turns;
    bool done = false;
    fix_begin(&f, false);
    memset(&g_reads, 0, sizeof(g_reads));
    g_reads.f = &f;
    lnv_a11y_tree_init_(&g_reads.tree, f.ui, lnv_default_allocator(), NULL, NULL);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, lnv_a11y_observe_, &g_reads.tree));
    lnv_strbuf_init(&g_reads.text, lnv_default_allocator());
    dt_pages_open(&f.pages, DT_PAGE_VOICE);
    for (turns = 0u; turns < 400u && !done; ++turns) {
        LnvA11yNews_ news;
        DtSystemStep s;
        uint32_t i;
        for (i = 0u; i < 20u; ++i) {
            fix_frame(&f);
            (void)lnv_a11y_news_(&g_reads.tree, f.now, &news);
        }
        s = dt_voice_step(&f.pages, &reader, step, waited, reads_expect);
        waited = s.stay ? waited + s.wait_ms : 0u;
        step += s.stay ? 0u : 1u;
        done = s.done;
        if (s.shot != NULL) g_reads.shots += 1u;
        if (s.shot != NULL && (strcmp(s.shot, "plain") == 0 || strcmp(s.shot, "edited") == 0)) LNV_CHECK_EQ_U64(g_reads.plain, 1u);       /* both are in the picture */
    }
    LNV_CHECK(done && step == 11u && g_reads.wrong == 0u);
    LNV_CHECK(g_reads.plain == 2u && g_reads.shots == 3u && g_reads.kinds == 2u);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, NULL, NULL));
    lnv_a11y_tree_destroy_(&g_reads.tree);
    lnv_strbuf_destroy(&g_reads.text);
    fix_end(&f);
}

static void test_color(void)
{
    Fix f;
    char *text;
    double built_ms = 0.0;
    size_t len;
    uint32_t i;
    fix_begin(&f, false);
    colors_begin(&f, LNV_DISPLAY_COLOR_HDR, 1.0f, 8.0f);
    dt_color_set(&f.pages, NULL, NULL, NULL);
    dt_pages_open(&f.pages, DT_PAGE_COLOR);
    LNV_CHECK(!dt_color_frame(&f.pages, 1u, 0));
    colors_tell();
    LNV_CHECK(says(&f, "col.lights", "现在不能比白更亮：八格一样白。"));
    /* The system gives more and more: the page follows, and the report has only where it went. */
    for (i = 0u; i <= 100u; ++i) {
        g_colors.display.headroom = 1.0f + 0.02f * (float)i;
        colors_tell();
    }
    LNV_CHECK(says(&f, "col.now", "屏幕：HDR，能比白更亮\n这个窗口现在用：广色域和 HDR（浮点）\n最亮能到白的 3.00 倍，这个屏幕最多 8.00 倍"));
    LNV_CHECK(says(&f, "col.lights", "到 3 倍为止应该一格比一格亮，再往右的差不多一样亮。第一格和普通的白一样。"));
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    for (i = 0u; (text = strstr(text, "余量")) != NULL; ++i) text += 6;
    LNV_CHECK(i >= 4u && i <= 7u);
    g_colors.display.headroom = 8.0f;
    colors_tell();
    LNV_CHECK(says(&f, "col.lights", "八格应该一格比一格亮，第一格和普通的白一样。"));
    /* The switch; and a page that is left and opened again has it as it was. */
    fix_frame(&f);
    tap(&f, "wide");
    LNV_CHECK(!g_colors.wide && f.pages.color.narrow && g_colors.asked == 1u);
    colors_tell();
    LNV_CHECK(says(&f, "col.vivid", "现在只有普通颜色：每一条左右两半一样。"));
    tap(&f, "wide");
    LNV_CHECK(g_colors.wide && !f.pages.color.narrow && g_colors.asked == 2u);
    /* Frames while nothing plays are not counted. */
    dt_color_shown(&f.pages, 1u, 995000000, 1000000000);
    dt_color_shown(&f.pages, 1u, 1095000000, 1100000000);
    LNV_CHECK_EQ_U64(f.pages.color.gaps, 0u);
    f.pages.color.plays = true;
    /* And of those that came late in the first seconds it is written whose fault it was. */
    f.pages.built_ms = &built_ms;
    f.pages.color.opened_ns = 1000000000;
    dt_color_shown(&f.pages, 5u, 1195000000, 1200000000);
    dt_color_shown(&f.pages, 6u, 1203000000, 1208000000);
    built_ms = 7.0;
    dt_color_shown(&f.pages, 9u, 1229000000, 1240000000);
    LNV_CHECK(f.pages.color.gaps == 2u && f.pages.color.worst_gap_ns == 32000000 && f.pages.color.gaps_ns == 40000000);
    dt_color_shown(&f.pages, 10u, 4095000000, 4100000000);
    LNV_CHECK_EQ_U64(f.pages.color.late_count, 1u);               /* later than that it is not looked at */
    dt_color_late(&f.pages);
    text = read_text(files_in(&f.folder, DT_REPORT_NAME), &len);
    LNV_CHECK(strstr(text, "颜色：打开或拨开关后 0.24 秒慢了：隔 32.0 毫秒，我们交出去隔 26.0 毫秒，中间画了没显示 2 帧，建管线 7 毫秒，那时余量 8.00 倍") != NULL);
    LNV_CHECK_EQ_U64(f.pages.color.late_count, 0u);               /* once */
    f.pages.color.plays = false;
    fix_end(&f);
}

#if defined(LNV_DEVICE_TEST_DRAWS)
static void colors_expect(bool good, const char *what)
{
    if (good) return;
    g_colors.wrong += 1u;
    if (!g_colors.never) lnv_test_failf(__FILE__, __LINE__, "%s", what);
}

static LnvResult never_records(const char *path)
{
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;
}

/* The self-test of the page, on displays of all kinds; and it sees it when the window does not get what it asks for. */
static void test_color_steps(void)
{
    static const LnvDisplayColor kinds[4] = {LNV_DISPLAY_COLOR_HDR, LNV_DISPLAY_COLOR_WIDE, LNV_DISPLAY_COLOR_SRGB, LNV_DISPLAY_COLOR_HDR};
    uint32_t k;
    for (k = 0u; k < 4u; ++k) {
        Fix f;
        uint32_t step = 0u, waited = 0u, turns = 0u;
        DtSystemStep s;
        fix_begin(&f, true);
        colors_begin(&f, kinds[k], kinds[k] == LNV_DISPLAY_COLOR_HDR ? 3.0f : 1.0f, 4.0f);
        g_colors.never = k == 3u;
        dt_color_set(&f.pages, f.dev, k == 0u ? files_in(&f.folder, "hdr.mp4") : NULL, k == 0u ? never_records : NULL);
        dt_pages_open(&f.pages, DT_PAGE_COLOR);
        do {
            fix_frame(&f);
            colors_tell();
            s = dt_color_step(&f.pages, step, waited, colors_expect);
            waited = s.stay ? waited + s.wait_ms : 0u;
            if (s.stay) lnv_sleep_ns(5 * LNV_NS_PER_MS);           /* the thread that records */
            else step += 1u;
        } while (!s.done && ++turns < 200u);
        LNV_CHECK(s.done && g_colors.asked == 2u);
        LNV_CHECK_EQ_U64(g_colors.wrong, k == 3u ? 2u : 0u);
        fix_end(&f);
    }
}

/* What is read back is right, there is a film with either curve in it, and a value that is a little off is found. */
static void test_color_proof(void)
{
    Fix f;
    DtColorProof proof;
    const char *why = NULL;
    double want[3];
    LnvVec2 at;
    fix_begin(&f, true);
    LNV_CHECK(!dt_color_prove(&f.pages, &proof, &why) && proof.looked == 0u);
    dt_color_set(&f.pages, f.dev, NULL, NULL);
    LNV_CHECK(dt_color_prove(&f.pages, &proof, &why));
    printf("  %u values, %u wrong, the worst has %.0f%% of what is allowed: %s\n", proof.looked, proof.wrong, proof.worst * 100.0, proof.at);
    LNV_CHECK_EQ_U64(proof.looked, 5u * 4u * 3u + 8u * 2u * 3u + 3u + 2u * DT_HDR_PATCHES * 3u);
    LNV_CHECK_EQ_U64(proof.wrong, 0u);
    LNV_CHECK(proof.worst > 0.0 && proof.worst <= 1.0);
    at = dt_hdr_patch(1u, want);
    LNV_CHECK_NEAR(want[0], 1.0, 0.0001);
    LNV_CHECK_NEAR(want[2], 1.0, 0.0001);
    LNV_CHECK_NEAR(at.x, 0.375, 0.0001);
    fix_end(&f);
}
#endif

/* What it measures instead of showing its pages: a line in Info.plist, which nobody corrects on the device. */
/* Pictures that come `step_ms` apart, and now and then a little sooner or later. */
static uint32_t missed_of(double step_ms, double jitter_ms, uint32_t n, double refresh_ms)
{
    static int64_t at[1024];
    uint32_t i;
    for (i = 0u; i < n && i < LNV_ARRAY_COUNT(at); ++i) at[i] = (int64_t)((1000.0 + (double)i * step_ms + (i % 3u == 1u ? jitter_ms : 0.0)) * 1e6);
    return bench_missed(at, n, refresh_ms);
}

/* What bench-frame-parts and the page for drawing say of a display that got no new picture. */
static void test_missed(void)
{
    int64_t at[5] = {0, 16666667, 50000000, 66666667, 83333333};
    LNV_CHECK_EQ_U64(missed_of(1000.0 / 60.0, 0.0, 480u, 1000.0 / 60.0), 0u);
    LNV_CHECK_EQ_U64(missed_of(1000.0 / 60.0, 3.0, 480u, 1000.0 / 60.0), 0u);          /* handed over late, seen in time */
    LNV_CHECK_EQ_U64(missed_of(18.7, 0.0, 427u, 1000.0 / 60.0), 52u);                  /* 2 ms too late, every time: 53.5 a second */
    LNV_CHECK_EQ_U64(missed_of(1000.0 / 60.0, 0.0, 480u, 1000.0 / 120.0), 479u);       /* every other one */
    LNV_CHECK_EQ_U64(bench_missed(at, 5u, 1000.0 / 60.0), 1u);
    LNV_CHECK_EQ_U64(missed_of(8.0, 0.0, 480u, 1000.0 / 60.0), 0u);                    /* more than it can show */
    LNV_CHECK_EQ_U64(bench_missed(at, 5u, 0.0), 0u);
    LNV_CHECK_EQ_U64(bench_missed(at, 1u, 10.0), 0u);
    LNV_CHECK_EQ_U64(bench_missed(at, 0u, 10.0), 0u);
}

static void test_measure(void)
{
    static const char *const k_wrong[] = {"--scene", "--seconds", "--seconds 0.4", "--seconds 21", "--seconds nan", "--seconds 8s", "--heat 601",
                                          "--heat 4294967297", "--heat -1", "effects", "--effect", "--effects --scene"};
    BsWhat what;
    size_t i;
    LNV_CHECK(bs_read("", &what) == LNV_OK);
    LNV_CHECK(strcmp(what.scene, "all") == 0 && what.seconds == 8.0 && what.heat_s == 0u && !what.effects);
    LNV_CHECK(bs_read("  --scene icons  --heat 300 --effects --seconds 2.5", &what) == LNV_OK);
    LNV_CHECK(strcmp(what.scene, "icons") == 0 && what.seconds == 2.5 && what.heat_s == 300u && what.effects);
    LNV_CHECK(bs_read("--scene a_name_that_is_much_longer_than_there_is_room_for", &what) == LNV_OK);
    LNV_CHECK(strlen(what.scene) == sizeof(what.scene) - 1u);           /* and fw_start does not know it */
    for (i = 0u; i < LNV_ARRAY_COUNT(k_wrong); ++i) LNV_CHECK(bs_read(k_wrong[i], &what) == LNV_ERR_INVALID_ARGUMENT);
}

LNV_TEST_SUITE(device_test) = {
    {"device_test.color", test_color},
#if defined(LNV_DEVICE_TEST_DRAWS)
    {"device_test.color_steps", test_color_steps},
    {"device_test.color_proof", test_color_proof},
#endif
    {"device_test.voice_steps", test_voice_steps},
    {"device_test.all_is_heard", test_all_is_heard},
    {"device_test.voice", test_voice},
    {"device_test.voice_off", test_voice_off},
    {"device_test.film", test_film},
    {"device_test.music", test_music},
    {"device_test.away", test_away},
    {"device_test.sound", test_sound},
    {"device_test.hushed", test_hushed},
    {"device_test.system", test_system},
    {"device_test.desk_pages", test_desk_pages},
    {"device_test.desk_not_on_a_phone", test_desk_not_on_a_phone},
    {"device_test.desk_steps", test_desk_steps},
    {"device_test.clean", test_clean},
    {"device_test.kept", test_kept},
    {"device_test.asked", test_asked},
    {"device_test.long", test_long},
    {"device_test.measure", test_measure},
    {"device_test.missed", test_missed},
    {"device_test.frames", test_frames},
    {"device_test.fingers", test_fingers},
    {"device_test.fits", test_fits},
    {"device_test.use", test_use},
    {"device_test.typing", test_typing},
#if defined(LNV_DEVICE_TEST_DRAWS)
    {"device_test.pictures", test_pictures},
    {"device_test.desk_pictures", test_desk_pictures},
#endif
};
LNV_TEST_SUITE_COUNT(device_test);

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(device_test),
    };
    return lnv_test_run(suites, 1u, argc, argv);
}
