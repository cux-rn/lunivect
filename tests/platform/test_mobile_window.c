/*
 * Tests: what the backends of Android and iOS share (T7-IOS-01, RFC-0025 §3.2, §4): the events a phone's one window gets, the numbers of
 * the fingers, the insets. On the host backend, so they run everywhere.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "mobile_window.h"

#include <math.h>
#include <string.h>

/* An allocator that has nothing left on request. */
typedef struct MwAlloc {
    LnvAllocator parent;
    bool empty;
} MwAlloc;

static void *mw_alloc(void *user, size_t size, size_t align)
{
    MwAlloc *a = (MwAlloc *)user;
    return a->empty ? NULL : a->parent.alloc(a->parent.user, size, align);
}

static void *mw_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    MwAlloc *a = (MwAlloc *)user;
    return a->empty ? NULL : a->parent.realloc(a->parent.user, ptr, old_size, new_size, align);
}

static void mw_free(void *user, void *ptr, size_t size, size_t align)
{
    MwAlloc *a = (MwAlloc *)user;
    a->parent.free(a->parent.user, ptr, size, align);
}

typedef struct Mw {
    MwAlloc mem;
    LnvAllocator alloc;                /* both borrowed by the context */
    LnvLogSink log;
    LnvContext *ctx;
    LnvPlatform *p;
    LnvPlatformWindow *w;
    LnvMobileShell_ s;
    int errors;
} Mw;

static void mw_log(void *user, const LnvLogRecord *rec)
{
    if (rec->level >= LNV_LOG_ERROR && strstr(rec->message, "trying again") != NULL) ((Mw *)user)->errors++;
}

static bool mw_open(Mw *m)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvEvent ev;
    memset(m, 0, sizeof(*m));
    m->mem.parent = *lnv_default_allocator();
    m->alloc = lnv_allocator_init();
    m->alloc.user = &m->mem;
    m->alloc.alloc = mw_alloc;
    m->alloc.realloc = mw_realloc;
    m->alloc.free = mw_free;
    m->log = lnv_log_sink_init();
    m->log.write = mw_log;
    m->log.user = m;
    m->log.min_level = LNV_LOG_ERROR;
    cd.allocator = &m->alloc;
    cd.log = &m->log;
    if (lnv_context_create(&cd, &m->ctx) != LNV_OK) return false;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    if (lnv_platform_create(m->ctx, &pd, &m->p) != LNV_OK) return false;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_UIKIT;
    wd.host_surface.window = m;
    if (lnv_platform_window_create(m->p, &wd, &m->w) != LNV_OK) return false;
    while (lnv_platform_poll_event(m->p, &ev)) {}
    m->s.os = "test";
    return true;
}

static void mw_close(Mw *m)
{
    lnv_platform_window_destroy(m->w);
    lnv_platform_destroy(m->p);
    (void)lnv_context_destroy(m->ctx);
}

/* The next event, which has to be this one. */
static LnvEvent mw_next(Mw *m, LnvEventType type, int line)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    if (!lnv_platform_poll_event(m->p, &ev)) {
        lnv_test_failf(__FILE__, line, "no event, expected 0x%x", (unsigned)type);
    } else if (ev.type != type) {
        lnv_test_failf(__FILE__, line, "event 0x%x, expected 0x%x", (unsigned)ev.type, (unsigned)type);
    }
    return ev;
}
#define MW_NEXT(type) mw_next(&m, type, __LINE__)

static bool mw_none(Mw *m)
{
    LnvEvent ev;
    return !lnv_platform_poll_event(m->p, &ev);
}

static void test_surface_and_size(void)
{
    Mw m;
    LnvEvent ev;
    LnvNativeSurface surf;
    int layer;
    LNV_REQUIRE(mw_open(&m));
    /* A size from before there is a window is the window's when it comes. 1290 by 2796 at 3: iPhone 15 Pro Max. */
    lnv_mobile_set_metrics_(&m.s, 1290, 2796, 3.0f);
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    LNV_CHECK_EQ_INT(m.w->width, 430);
    LNV_CHECK_EQ_INT(m.w->height, 932);
    LNV_CHECK_EQ_INT(m.w->pixel_width, 1290);
    LNV_CHECK_NEAR(m.w->scale, 3.0, 0.0);
    LNV_CHECK(mw_none(&m));

    memset(&surf, 0, sizeof(surf));
    surf.kind = LNV_NATIVE_SURFACE_UIKIT;
    surf.layer = &layer;
    lnv_mobile_surface_created_(m.p, &m.s, &surf, 5);
    ev = MW_NEXT(LNV_EVENT_SURFACE_CREATED);
    LNV_CHECK_EQ_INT(ev.window_id, m.w->id);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 5);
    LNV_CHECK(m.w->surface.layer == (void *)&layer);
    ev = MW_NEXT(LNV_EVENT_WINDOW_RESIZED);
    LNV_CHECK_EQ_INT(ev.u.window.width, 430);
    LNV_CHECK_EQ_INT(ev.u.window.pixel_height, 2796);
    LNV_CHECK_NEAR(ev.u.window.scale, 3.0, 0.0);
    lnv_mobile_surface_created_(m.p, &m.s, NULL, 6);   /* keeps the one it has */
    LNV_CHECK(m.w->surface.layer == (void *)&layer);
    (void)MW_NEXT(LNV_EVENT_SURFACE_CREATED);
    (void)MW_NEXT(LNV_EVENT_WINDOW_RESIZED);

    /* Only what changed. */
    lnv_mobile_configured_(m.p, &m.s, 1290, 2796, 3.0f, 7);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_configured_(m.p, &m.s, 2796, 1290, 3.0f, 7);
    ev = MW_NEXT(LNV_EVENT_WINDOW_RESIZED);
    LNV_CHECK_EQ_INT(ev.u.window.width, 932);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_configured_(m.p, &m.s, 0, 0, 2.0f, 8);
    ev = MW_NEXT(LNV_EVENT_WINDOW_SCALE_CHANGED);
    LNV_CHECK_EQ_INT(ev.u.window.width, 1398);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_configured_(m.p, &m.s, 640, 480, 1.0f, 9);
    (void)MW_NEXT(LNV_EVENT_WINDOW_SCALE_CHANGED);
    (void)MW_NEXT(LNV_EVENT_WINDOW_RESIZED);
    /* Nonsense keeps what there was. */
    lnv_mobile_configured_(m.p, &m.s, -4, 480, NAN, 10);
    lnv_mobile_configured_(m.p, &m.s, 0, 0, -1.0f, 10);
    LNV_CHECK(mw_none(&m));
    LNV_CHECK_EQ_INT(m.w->pixel_width, 640);

    lnv_mobile_resized_(m.p, &m.s, 11);                /* the system says so: it is said again */
    (void)MW_NEXT(LNV_EVENT_WINDOW_RESIZED);
    lnv_mobile_exposed_(m.p, &m.s, 12);
    (void)MW_NEXT(LNV_EVENT_WINDOW_EXPOSED);

    LNV_CHECK(lnv_mobile_surface_destroyed_(m.p, &m.s, 13));
    LNV_CHECK(m.w->surface.layer == NULL);
    (void)MW_NEXT(LNV_EVENT_SURFACE_DESTROYED);
    lnv_mobile_detach_(&m.s);
    LNV_CHECK(!lnv_mobile_surface_destroyed_(m.p, &m.s, 14));   /* nobody to wait for */
    lnv_mobile_surface_created_(m.p, &m.s, &surf, 15);
    lnv_mobile_resized_(m.p, &m.s, 15);
    lnv_mobile_exposed_(m.p, &m.s, 15);
    lnv_mobile_configured_(m.p, &m.s, 100, 100, 1.0f, 15);
    LNV_CHECK(mw_none(&m));
    LNV_CHECK_EQ_INT(m.s.pixel_w, 100);
    mw_close(&m);
}

static void test_focus_and_background(void)
{
    Mw m;
    LnvEvent ev;
    LNV_REQUIRE(mw_open(&m));
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    lnv_mobile_foreground_(m.p, &m.s, 1);              /* has not been away */
    lnv_mobile_foreground_soon_(m.p, &m.s, 1);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_focus_(m.p, &m.s, true, 2);
    lnv_mobile_focus_(m.p, &m.s, true, 2);
    ev = MW_NEXT(LNV_EVENT_WINDOW_FOCUS_GAINED);
    LNV_CHECK_EQ_INT(ev.window_id, m.w->id);
    LNV_CHECK(mw_none(&m));

    /* Losing the focus is not going to the background. */
    lnv_mobile_focus_(m.p, &m.s, false, 3);
    (void)MW_NEXT(LNV_EVENT_WINDOW_FOCUS_LOST);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_background_(m.p, &m.s, 4);
    ev = MW_NEXT(LNV_EVENT_WILL_ENTER_BACKGROUND);
    LNV_CHECK_EQ_INT(ev.window_id, 0);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 4);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_BACKGROUND);
    LNV_CHECK(m.s.backgrounded);
    lnv_mobile_foreground_soon_(m.p, &m.s, 5);
    (void)MW_NEXT(LNV_EVENT_WILL_ENTER_FOREGROUND);
    LNV_CHECK(m.s.backgrounded);
    lnv_mobile_foreground_(m.p, &m.s, 6);
    lnv_mobile_focus_(m.p, &m.s, true, 6);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_FOREGROUND);
    (void)MW_NEXT(LNV_EVENT_WINDOW_FOCUS_GAINED);
    LNV_CHECK(!m.s.backgrounded);
    lnv_mobile_foreground_soon_(m.p, &m.s, 7);         /* it is here already */
    lnv_mobile_foreground_(m.p, &m.s, 7);
    LNV_CHECK(mw_none(&m));

    /* The focus belongs to the application: a window made later is told, one that lost it is not told twice. */
    lnv_mobile_detach_(&m.s);
    lnv_mobile_attach_(m.p, &m.s, m.w, 7);
    (void)MW_NEXT(LNV_EVENT_WINDOW_FOCUS_GAINED);
    lnv_mobile_detach_(&m.s);
    lnv_mobile_focus_(m.p, &m.s, false, 8);
    lnv_mobile_attach_(m.p, &m.s, m.w, 8);
    lnv_mobile_focus_(m.p, &m.s, false, 8);
    LNV_CHECK(mw_none(&m));

    lnv_mobile_low_memory_(m.p, LNV_MEM_PRESSURE_CRITICAL, 9);
    ev = MW_NEXT(LNV_EVENT_LOW_MEMORY);
    LNV_CHECK_EQ_INT(ev.u.low_memory.level, LNV_MEM_PRESSURE_CRITICAL);
    LNV_CHECK_EQ_INT(ev.window_id, 0);
    lnv_mobile_terminating_(m.p, 10);
    (void)MW_NEXT(LNV_EVENT_TERMINATING);
    LNV_CHECK(mw_none(&m));
    mw_close(&m);
}

/* iOS shows a program in the background dark and then light, for the pictures of the list of programs: the program is not to see that. */
static void test_theme(void)
{
    Mw m;
    LnvEvent ev;
    LNV_REQUIRE(mw_open(&m));
    lnv_mobile_theme_(m.p, &m.s, LNV_THEME_LIGHT, 1);          /* what it begins with is asked for */
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    lnv_mobile_theme_(m.p, &m.s, LNV_THEME_LIGHT, 2);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_theme_(m.p, &m.s, LNV_THEME_DARK, 3);
    ev = MW_NEXT(LNV_EVENT_THEME_CHANGED);
    LNV_CHECK_EQ_INT(ev.window_id, 0);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 3);

    lnv_mobile_background_(m.p, &m.s, 4);
    (void)MW_NEXT(LNV_EVENT_WILL_ENTER_BACKGROUND);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_BACKGROUND);
    lnv_mobile_theme_(m.p, &m.s, LNV_THEME_LIGHT, 5);
    lnv_mobile_theme_(m.p, &m.s, LNV_THEME_DARK, 6);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_foreground_soon_(m.p, &m.s, 7);
    (void)MW_NEXT(LNV_EVENT_WILL_ENTER_FOREGROUND);
    lnv_mobile_foreground_(m.p, &m.s, 8);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_FOREGROUND);
    LNV_CHECK(mw_none(&m));

    /* And another one when it comes back is told, once, before the first frame. */
    lnv_mobile_background_(m.p, &m.s, 9);
    (void)MW_NEXT(LNV_EVENT_WILL_ENTER_BACKGROUND);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_BACKGROUND);
    lnv_mobile_theme_(m.p, &m.s, LNV_THEME_LIGHT, 10);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_foreground_soon_(m.p, &m.s, 11);
    (void)MW_NEXT(LNV_EVENT_WILL_ENTER_FOREGROUND);
    (void)MW_NEXT(LNV_EVENT_THEME_CHANGED);
    lnv_mobile_foreground_(m.p, &m.s, 12);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_FOREGROUND);
    LNV_CHECK(mw_none(&m));
    mw_close(&m);
}

/* Fill the queue so that the next event needs memory, and take the memory away. */
static void mw_starve(Mw *m)
{
    while (m->p->queue.count < m->p->queue.capacity) lnv_mobile_exposed_(m->p, &m->s, 1);
    m->mem.empty = true;
}

static void mw_feed(Mw *m)
{
    LnvEvent ev;
    m->mem.empty = false;
    while (lnv_platform_poll_event(m->p, &ev)) LNV_CHECK_EQ_INT(ev.type, LNV_EVENT_WINDOW_EXPOSED);
}

static void test_no_memory(void)
{
    Mw m;
    LnvEvent ev;
    LNV_REQUIRE(mw_open(&m));
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    lnv_mobile_exposed_(m.p, &m.s, 1);                 /* the queue has a buffer */
    LNV_REQUIRE(!lnv_mobile_owes_(&m.s));

    mw_starve(&m);
    m.errors = 0;
    LNV_CHECK(lnv_mobile_surface_destroyed_(m.p, &m.s, 20));
    LNV_CHECK(lnv_mobile_owes_(&m.s));
    lnv_mobile_background_(m.p, &m.s, 21);
    LNV_CHECK_EQ_INT(m.errors, 2);
    lnv_mobile_retry_(m.p, &m.s);
    lnv_mobile_retry_(m.p, &m.s);
    (void)lnv_mobile_surface_destroyed_(m.p, &m.s, 20);
    lnv_mobile_background_(m.p, &m.s, 21);
    LNV_CHECK_EQ_INT(m.errors, 2);                     /* said once, however often it is tried and happens */
    LNV_CHECK(lnv_mobile_owes_(&m.s));
    mw_feed(&m);
    lnv_mobile_retry_(m.p, &m.s);
    ev = MW_NEXT(LNV_EVENT_SURFACE_DESTROYED);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 20);             /* when it happened */
    LNV_CHECK_EQ_INT(ev.window_id, m.w->id);
    ev = MW_NEXT(LNV_EVENT_WILL_ENTER_BACKGROUND);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 21);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_BACKGROUND);
    LNV_CHECK(!lnv_mobile_owes_(&m.s));
    lnv_mobile_retry_(m.p, &m.s);
    LNV_CHECK(mw_none(&m));

    /* Room for one of the two only: the other one comes later, and neither comes twice. */
    while (m.p->queue.count + 1u < m.p->queue.capacity) lnv_mobile_exposed_(m.p, &m.s, 1);
    m.mem.empty = true;
    lnv_mobile_background_(m.p, &m.s, 30);
    LNV_CHECK(lnv_mobile_owes_(&m.s));
    LNV_CHECK(!m.s.owes_will_background);
    m.mem.empty = false;
    lnv_mobile_retry_(m.p, &m.s);
    while (lnv_platform_poll_event(m.p, &ev) && ev.type == LNV_EVENT_WINDOW_EXPOSED) {}
    LNV_CHECK_EQ_INT(ev.type, LNV_EVENT_WILL_ENTER_BACKGROUND);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_BACKGROUND);
    LNV_CHECK(mw_none(&m));

    /* A window that is destroyed takes its own debt with it, not the application's. */
    lnv_mobile_exposed_(m.p, &m.s, 1);
    mw_starve(&m);
    (void)lnv_mobile_surface_destroyed_(m.p, &m.s, 40);
    lnv_mobile_background_(m.p, &m.s, 41);
    lnv_mobile_detach_(&m.s);
    LNV_CHECK(!m.s.owes_surface_destroyed);
    LNV_CHECK(lnv_mobile_owes_(&m.s));
    mw_feed(&m);
    lnv_mobile_retry_(m.p, &m.s);
    (void)MW_NEXT(LNV_EVENT_WILL_ENTER_BACKGROUND);
    (void)MW_NEXT(LNV_EVENT_DID_ENTER_BACKGROUND);
    LNV_CHECK(mw_none(&m));
    mw_close(&m);
}

static void test_insets(void)
{
    Mw m;
    LnvMobileEdges_ e;
    LnvWindowInsets in;
    LNV_REQUIRE(mw_open(&m));
    memset(&e, 0, sizeof(e));
    e.bars[1] = 60.0f;
    e.bars[3] = 48.0f;
    e.cutout[1] = 90.0f;
    e.cutout[0] = -5.0f;
    e.keyboard[3] = 600.0f;
    e.gestures[0] = 45.0f;
    e.gestures[1] = 77.0f;                             /* the platform has no field for a top one */
    e.gestures[2] = NAN;
    e.gestures[3] = 48.0f;
    in = lnv_mobile_insets_of_(&e, 3.0f);
    LNV_CHECK_NEAR(in.safe_top, 30.0, 1e-5);           /* the larger one, not the sum */
    LNV_CHECK_NEAR(in.safe_bottom, 16.0, 1e-5);
    LNV_CHECK_NEAR(in.safe_left, 0.0, 0.0);
    LNV_CHECK_NEAR(in.ime_bottom, 200.0, 1e-4);
    LNV_CHECK_NEAR(in.gesture_left, 15.0, 1e-5);
    LNV_CHECK_NEAR(in.gesture_right, 0.0, 0.0);
    LNV_CHECK_NEAR(in.gesture_bottom, 16.0, 1e-5);
    LNV_CHECK(in.ime_visible);
    e.keyboard[3] = 0.0f;
    in = lnv_mobile_insets_of_(&e, 0.0f);              /* not known yet: 1 */
    LNV_CHECK(!in.ime_visible);
    LNV_CHECK_NEAR(in.safe_top, 90.0, 0.0);
    e.keyboard_visible = true;                         /* one that floats covers no edge */
    LNV_CHECK(lnv_mobile_insets_of_(&e, 3.0f).ime_visible);

    in = lnv_window_insets_default();
    lnv_mobile_insets_(m.p, &m.s, &in, true, 1);       /* no window */
    LNV_CHECK(mw_none(&m));
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    m.w->insets = lnv_window_insets_default();
    lnv_mobile_insets_(m.p, &m.s, &in, false, 2);
    LNV_CHECK(mw_none(&m));
    lnv_mobile_insets_(m.p, &m.s, &in, true, 3);       /* the first time also when all are 0 */
    (void)MW_NEXT(LNV_EVENT_INSETS_CHANGED);
    lnv_mobile_insets_(m.p, &m.s, &in, true, 4);
    LNV_CHECK(mw_none(&m));
    in.safe_top = 59.0f;
    lnv_mobile_insets_(m.p, &m.s, &in, false, 5);
    (void)MW_NEXT(LNV_EVENT_INSETS_CHANGED);
    LNV_CHECK_NEAR(m.w->insets.safe_top, 59.0, 0.0);
    lnv_mobile_insets_(m.p, &m.s, &in, false, 6);
    LNV_CHECK(mw_none(&m));
    /* The next window has never heard of them, so it does, also when they are the same as those of the one before. */
    memset(&in, 0, sizeof(in));
    lnv_mobile_detach_(&m.s);
    memset(&m.w->insets, 0, sizeof(m.w->insets));
    lnv_mobile_attach_(m.p, &m.s, m.w, 7);
    lnv_mobile_insets_(m.p, &m.s, &in, true, 8);
    (void)MW_NEXT(LNV_EVENT_INSETS_CHANGED);
    LNV_CHECK(mw_none(&m));
    mw_close(&m);
}

static void test_display(void)
{
    Mw m;
    LnvDisplayInfo d;
    LnvDisplayInfoEx x;
    LNV_REQUIRE(mw_open(&m));
    memset(&d, 0, sizeof(d));
    memset(&x, 0, sizeof(x));
    lnv_mobile_set_metrics_(&m.s, 1290, 2796, 3.0f);
    lnv_mobile_display_(&m.s, "one", 120.0f, &d);
    LNV_CHECK(strcmp(d.name, "one") == 0);
    LNV_CHECK_NEAR(d.usable_bounds.h, 932.0, 1e-4);    /* no window: all of it */
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    m.w->insets.safe_top = 59.0f;
    m.w->insets.safe_bottom = 34.0f;
    lnv_mobile_display_(&m.s, "one", 120.0f, &d);
    LNV_CHECK_NEAR(d.bounds.w, 430.0, 1e-4);
    LNV_CHECK_NEAR(d.bounds.h, 932.0, 1e-4);
    LNV_CHECK_NEAR(d.usable_bounds.y, 59.0, 1e-4);
    LNV_CHECK_NEAR(d.usable_bounds.w, 430.0, 1e-4);
    LNV_CHECK_NEAR(d.usable_bounds.h, 839.0, 1e-4);
    LNV_CHECK_NEAR(d.content_scale, 3.0, 0.0);
    LNV_CHECK_NEAR(d.refresh_rate, 120.0, 0.0);
    lnv_mobile_display_ex_(&m.s, 120.0f, &x);
    LNV_CHECK_EQ_INT(x.pixel_w, 1290);
    LNV_CHECK_EQ_INT(x.desktop_h, 2796);
    LNV_CHECK_EQ_INT(x.usable_y, 177);
    LNV_CHECK_EQ_INT(x.usable_h, 2517);
    LNV_CHECK(x.primary);
    m.w->insets.safe_top = 5000.0f;                    /* more than there is */
    lnv_mobile_display_(&m.s, "one", 120.0f, &d);
    LNV_CHECK_NEAR(d.usable_bounds.h, 0.0, 0.0);
    mw_close(&m);
}

static LnvMobilePointer_ mw_at(LnvEventType type, uint64_t id, float x, int64_t ns)
{
    LnvMobilePointer_ at;
    memset(&at, 0, sizeof(at));
    at.type = type;
    at.pointer_type = LNV_POINTER_TOUCH;
    at.id = id;
    at.x = x;
    at.y = 10.0f;
    at.pressure = 0.5f;
    at.ns = ns;
    return at;
}

static void test_pointer(void)
{
    Mw m;
    LnvEvent ev;
    LnvMobilePointer_ at = mw_at(LNV_EVENT_POINTER_DOWN, 1, 4.5f, 100);
    LNV_REQUIRE(mw_open(&m));
    lnv_mobile_pointer_(m.p, &m.s, &at);               /* no window */
    LNV_CHECK(mw_none(&m));
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    at.mods = LNV_MOD_SHIFT;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_DOWN);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 100);
    LNV_CHECK_EQ_INT(ev.u.pointer.pointer_type, LNV_POINTER_TOUCH);
    LNV_CHECK_EQ_INT(ev.u.pointer.pointer_id, 1);
    LNV_CHECK_EQ_INT(ev.u.pointer.button, LNV_BUTTON_LEFT);
    LNV_CHECK_EQ_INT(ev.u.pointer.buttons, LNV_BUTTON_MASK(LNV_BUTTON_LEFT));
    LNV_CHECK_EQ_INT(ev.u.pointer.clicks, 1);
    LNV_CHECK_EQ_INT(ev.u.pointer.mods, LNV_MOD_SHIFT);
    LNV_CHECK_NEAR(ev.u.pointer.x, 4.5, 0.0);
    LNV_CHECK_NEAR(ev.u.pointer.pressure, 0.5, 0.0);
    at.type = LNV_EVENT_POINTER_MOVE;
    at.pressure = 7.0f;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_MOVE);
    LNV_CHECK_EQ_INT(ev.u.pointer.button, 0);
    LNV_CHECK_EQ_INT(ev.u.pointer.buttons, LNV_BUTTON_MASK(LNV_BUTTON_LEFT));
    LNV_CHECK_NEAR(ev.u.pointer.pressure, 1.0, 0.0);
    at.type = LNV_EVENT_POINTER_UP;
    at.pressure = -1.0f;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_UP);
    LNV_CHECK_EQ_INT(ev.u.pointer.button, LNV_BUTTON_LEFT);
    LNV_CHECK_EQ_INT(ev.u.pointer.buttons, 0);
    LNV_CHECK_NEAR(ev.u.pointer.pressure, 0.0, 0.0);
    at.type = LNV_EVENT_POINTER_DOWN;
    at.pointer_type = LNV_POINTER_MOUSE;
    at.id = 0u;
    at.button = LNV_BUTTON_RIGHT;
    at.pressure = NAN;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_DOWN);
    LNV_CHECK_EQ_INT(ev.u.pointer.button, LNV_BUTTON_RIGHT);
    LNV_CHECK_EQ_INT(ev.u.pointer.buttons, LNV_BUTTON_MASK(LNV_BUTTON_RIGHT));
    LNV_CHECK_NEAR(ev.u.pointer.pressure, 1.0, 0.0);
    at.type = LNV_EVENT_POINTER_UP;
    at.clicks = 2u;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_UP);
    LNV_CHECK_EQ_INT(ev.u.pointer.clicks, 2);
    at.type = LNV_EVENT_POINTER_MOVE;             /* over the window, without a button */
    at.in_air = true;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_MOVE);
    LNV_CHECK_EQ_INT(ev.u.pointer.buttons, 0);
    LNV_CHECK_EQ_INT(ev.u.pointer.clicks, 0);
    at.in_air = false;
    at.type = LNV_EVENT_POINTER_CANCEL;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    ev = MW_NEXT(LNV_EVENT_POINTER_CANCEL);
    LNV_CHECK_EQ_INT(ev.u.pointer.button, 0);
    LNV_CHECK_EQ_INT(ev.u.pointer.buttons, 0);
    at.x = INFINITY;
    lnv_mobile_pointer_(m.p, &m.s, &at);
    LNV_CHECK(mw_none(&m));
    mw_close(&m);
}

static void test_touch_ids(void)
{
    LnvMobileTouches_ t;
    static const char keys[LNV_MOBILE_TOUCHES_ + 1u] = {0};
    uint32_t i;
    memset(&t, 0, sizeof(t));
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[0]), 1);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[1]), 2);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[2]), 3);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_id_(&t, &keys[1]), 2);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[1]), 2);   /* down already */
    lnv_mobile_touch_up_(&t, &keys[1]);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_id_(&t, &keys[1]), 0);
    lnv_mobile_touch_up_(&t, &keys[1]);                          /* not down */
    lnv_mobile_touch_up_(&t, NULL);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_id_(&t, &keys[2]), 3);     /* a finger keeps its number when another one goes */
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[3]), 2);   /* the lowest free one */
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, NULL), 0);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_id_(&t, NULL), 0);
    for (i = 4u; i <= LNV_MOBILE_TOUCHES_; ++i) LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[i]), i);
    LNV_CHECK_EQ_INT(lnv_mobile_touch_down_(&t, &keys[1]), 0);   /* full */
}

static void test_moves(void)
{
    Mw m;
    LnvMobileMoves_ mv;
    LnvEvent ev;
    LnvMobilePointer_ at;
    int64_t last = 0;
    uint32_t i, n = 0u;
    LNV_REQUIRE(mw_open(&m));
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    memset(&mv, 0, sizeof(mv));
    /* All of one finger, then all of the other one. */
    for (i = 0u; i < 6u; ++i) {
        at = mw_at(LNV_EVENT_POINTER_MOVE, 1u + i / 3u, (float)i, 100 + 4 * (int64_t)(i % 3u));
        lnv_mobile_move_(m.p, &m.s, &mv, &at);
    }
    LNV_CHECK(mw_none(&m));
    lnv_mobile_moves_send_(m.p, &m.s, &mv);
    for (i = 0u; i < 6u; ++i) {
        ev = MW_NEXT(LNV_EVENT_POINTER_MOVE);
        LNV_CHECK_EQ_INT(ev.timestamp_ns, 100 + 4 * (int64_t)(i / 2u));
        LNV_CHECK_EQ_INT(ev.u.pointer.pointer_id, 1u + i % 2u);   /* at the same time: as they came */
        LNV_CHECK_NEAR(ev.u.pointer.x, (double)(i / 2u + 3u * (i % 2u)), 0.0);
    }
    LNV_CHECK(mw_none(&m));
    lnv_mobile_moves_send_(m.p, &m.s, &mv);
    LNV_CHECK(mw_none(&m));
    /* More than fit: none is lost. */
    for (i = 0u; i < 2u * LNV_MOBILE_MOVES_ + 3u; ++i) {
        at = mw_at(LNV_EVENT_POINTER_MOVE, 1u, (float)i, 1000 + (int64_t)i);
        lnv_mobile_move_(m.p, &m.s, &mv, &at);
    }
    lnv_mobile_moves_send_(m.p, &m.s, &mv);
    while (lnv_platform_poll_event(m.p, &ev)) {
        LNV_CHECK(ev.timestamp_ns > last);
        LNV_CHECK_NEAR(ev.u.pointer.x, (double)n, 0.0);
        last = ev.timestamp_ns;
        n++;
    }
    LNV_CHECK_EQ_INT(n, 2u * LNV_MOBILE_MOVES_ + 3u);
    mw_close(&m);
}

static void test_can_open(void)
{
    Mw m;
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LNV_REQUIRE(mw_open(&m));
    LNV_CHECK_OK(lnv_mobile_can_open_(m.p, &m.s, NULL));
    LNV_CHECK_OK(lnv_mobile_can_open_(m.p, &m.s, &d));
    d.flags |= LNV_PLATFORM_WINDOW_TRANSPARENT;
    LNV_CHECK_EQ_INT(lnv_mobile_can_open_(m.p, &m.s, &d), LNV_ERR_UNSUPPORTED);
    d.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE;
    LNV_CHECK_EQ_INT(lnv_mobile_can_open_(m.p, &m.s, &d), LNV_ERR_UNSUPPORTED);
    d.flags = 0u;
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    LNV_CHECK_EQ_INT(lnv_mobile_can_open_(m.p, &m.s, &d), LNV_ERR_UNSUPPORTED);   /* a second one */
    lnv_mobile_detach_(&m.s);
    LNV_CHECK_OK(lnv_mobile_can_open_(m.p, &m.s, &d));
    mw_close(&m);
}

static void test_plan(void)
{
    const int64_t ms = LNV_NS_PER_MS, t0 = 1000 * LNV_NS_PER_MS;
    LnvMobileLink_ l;
    LnvMobilePlan_ plan;
    int64_t t, i, frames = 0;
    memset(&l, 0, sizeof(l));
    for (t = t0; t < t0 + 1000 * ms; t += 8 * ms) LNV_CHECK(lnv_mobile_plan_(&l, t, 0).run);   /* it is being drawn */
    /* Nothing any more: a few more frames, then it stands still until somebody wakes the platform. */
    for (;; t += 8 * ms, ++frames) {
        plan = lnv_mobile_plan_(&l, t, INT64_MAX);
        if (!plan.run || frames > 100) break;
    }
    LNV_CHECK(frames >= 12 && frames <= 13);
    LNV_CHECK(plan.wake_ns == INT64_MAX);
    LNV_CHECK(lnv_mobile_plan_(&l, t, 0).run);         /* and it starts from the beginning */
    LNV_CHECK(lnv_mobile_plan_(&l, t + 8 * ms, INT64_MAX).run);
    /* The caret blinks in half a second: stopped until then. */
    t += 8 * ms + LNV_MOBILE_LINGER_NS_;
    plan = lnv_mobile_plan_(&l, t, t + 500 * ms);
    LNV_CHECK(!plan.run);
    LNV_CHECK(plan.wake_ns == t + 500 * ms);
    /* Something every 15 ms: not stopped and started each time. */
    LNV_CHECK(lnv_mobile_plan_(&l, t, t + 15 * ms).run);
    LNV_CHECK(lnv_mobile_plan_(&l, t + 90 * ms, INT64_MAX).run);
    LNV_CHECK(lnv_mobile_plan_(&l, t + 100 * ms, t - 5 * ms).run);   /* was due already */
    /* 30 frames a second, and the display calls 30 times: the next one is always 33 ms away, and that is no reason to stop. */
    l.period_ns = 33 * ms;
    for (i = 0; i < 10; ++i) LNV_CHECK(lnv_mobile_plan_(&l, t + (200 + i * 33) * ms, t + (233 + i * 33) * ms).run);
    LNV_CHECK(lnv_mobile_plan_(&l, t + 600 * ms, t + 700 * ms).run);
    LNV_CHECK(!lnv_mobile_plan_(&l, t + 710 * ms, t + 810 * ms).run);
}

static uint32_t mw_count(Mw *m, LnvEventType type)
{
    LnvEvent ev;
    uint32_t n = 0u;
    while (lnv_platform_poll_event(m->p, &ev)) n += ev.type == type ? 1u : 0u;
    return n;
}

/* The speed of the display was 60 for the application, whatever it was (KI-2275). */
static void test_refresh(void)
{
    static const float none[5] = {0.0f, -1.0f, 5000.0f, NAN, INFINITY};
    Mw m;
    LnvMobilePace_ pace;
    uint32_t i;
    LNV_REQUIRE(mw_open(&m));
    memset(&pace, 0, sizeof(pace));
    lnv_mobile_attach_(m.p, &m.s, m.w, 1);
    (void)mw_count(&m, 0u);
    lnv_mobile_refresh_(m.p, &pace, 60.0f, 2);
    LNV_CHECK_NEAR(pace.now_hz, 60.0, 0.0);
    LNV_CHECK_EQ_U64(mw_count(&m, LNV_EVENT_DISPLAYS_CHANGED), 0u);    /* nobody has asked yet */
    lnv_mobile_refresh_(m.p, &pace, 120.0f, 3);
    LNV_CHECK_NEAR(pace.now_hz, 120.0, 0.0);
    LNV_CHECK_EQ_U64(mw_count(&m, LNV_EVENT_DISPLAYS_CHANGED), 1u);
    lnv_mobile_refresh_(m.p, &pace, 120.001f, 4);                      /* the period in nanoseconds is not exact */
    for (i = 0u; i < 5u; ++i) lnv_mobile_refresh_(m.p, &pace, none[i], 5);
    LNV_CHECK_EQ_U64(mw_count(&m, LNV_EVENT_DISPLAYS_CHANGED), 0u);
    LNV_CHECK_NEAR(pace.now_hz, 120.0, 0.01);
    lnv_mobile_refresh_(m.p, &pace, 90.0f, 6);
    LNV_CHECK_EQ_U64(mw_count(&m, LNV_EVENT_DISPLAYS_CHANGED), 1u);
    mw_close(&m);
}

static void test_pace(void)
{
    const int64_t ms = LNV_NS_PER_MS;
    LnvMobilePace_ pace;
    int64_t t = 1000 * ms, look = 0;
    uint32_t i;
    memset(&pace, 0, sizeof(pace));
    pace.now_hz = 60.0f;
    pace.best_hz = 120.0f;
    /* The caret blinks twice in a second: the display stays as slow as it likes. */
    for (i = 0u; i < 6u; ++i, t += 500 * ms) {
        LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t));
        LNV_CHECK(!lnv_mobile_pace_rest_(&pace, t, &look));
        LNV_CHECK(look == INT64_MAX);
    }
    /* Something moves: asked for once, with the second frame. */
    LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t));
    LNV_CHECK(lnv_mobile_pace_frame_(&pace, 0.0f, t += 16 * ms));
    LNV_CHECK_NEAR(pace.asked_hz, 120.0, 0.0);
    for (i = 0u; i < 50u; ++i) LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t += 8 * ms));
    /* It has ended, and begins again half a second later: nothing is said. */
    LNV_CHECK(!lnv_mobile_pace_rest_(&pace, t + 5 * ms, &look));
    LNV_CHECK(look == t + LNV_MOBILE_PACE_REST_NS_);
    LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t += 500 * ms));
    LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t += 8 * ms));
    /* Then for good: given back once. */
    LNV_CHECK(!lnv_mobile_pace_rest_(&pace, look - 1, &look));
    LNV_CHECK(look == t + LNV_MOBILE_PACE_REST_NS_);
    LNV_CHECK(lnv_mobile_pace_rest_(&pace, look, &look));
    LNV_CHECK_NEAR(pace.asked_hz, 0.0, 0.0);
    LNV_CHECK(look == INT64_MAX);
    LNV_CHECK(!lnv_mobile_pace_rest_(&pace, t + 60 * LNV_NS_PER_SEC, &look));
    /* The application wants 30: the display shows each frame four times, or goes that slow. */
    t += 60 * LNV_NS_PER_SEC;
    LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 30.0f, t));
    LNV_CHECK(lnv_mobile_pace_frame_(&pace, 30.0f, t += 33 * ms));
    LNV_CHECK_NEAR(pace.asked_hz, 30.0, 0.01);
    LNV_CHECK(lnv_mobile_pace_frame_(&pace, 0.0f, t += 33 * ms));      /* the limit is taken away */
    LNV_CHECK_NEAR(pace.asked_hz, 120.0, 0.0);
    /* What the display can do is not known: the system is left alone. */
    memset(&pace, 0, sizeof(pace));
    LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t));
    LNV_CHECK(!lnv_mobile_pace_frame_(&pace, 0.0f, t + 8 * ms));
    LNV_CHECK(!lnv_mobile_pace_rest_(&pace, t + 10 * LNV_NS_PER_SEC, &look));
}

LNV_TEST_SUITE(mobile_window) = {
    { "mobile.surface_and_size", test_surface_and_size },
    { "mobile.focus_and_background", test_focus_and_background },
    { "mobile.theme", test_theme },
    { "mobile.no_memory", test_no_memory },
    { "mobile.insets", test_insets },
    { "mobile.display", test_display },
    { "mobile.pointer", test_pointer },
    { "mobile.touch_ids", test_touch_ids },
    { "mobile.moves", test_moves },
    { "mobile.can_open", test_can_open },
    { "mobile.plan", test_plan },
    { "mobile.refresh", test_refresh },
    { "mobile.pace", test_pace },
};
LNV_TEST_SUITE_COUNT(mobile_window);
