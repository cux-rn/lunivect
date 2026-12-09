/*
 * Lunivect UI - Phase 2 media, Canvas & TextField widget tests + LNV_WIDGETS_BASIC
 * (T2-UI-02 PR 3, RFC-0011 §2, §6, §13).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/core.h"
#include "lunivect/ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct WmAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    bool fail_armed;
    uint64_t fail_countdown;
} WmAllocStats;

static void *wm_alloc(void *user, size_t size, size_t align)
{
    WmAllocStats *s = (WmAllocStats *)user;
    (void)align;
    if (s->fail_armed) {
        if (s->fail_countdown == 0u) return NULL;
        s->fail_countdown--;
    }
    s->allocs++;
    return malloc(size > 0u ? size : 1u);
}

static void *wm_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    WmAllocStats *s = (WmAllocStats *)user;
    (void)old_size;
    (void)align;
    if (s->fail_armed) {
        if (s->fail_countdown == 0u) return NULL;
        s->fail_countdown--;
    }
    s->reallocs++;
    return realloc(ptr, new_size > 0u ? new_size : 1u);
}

static void wm_free(void *user, void *ptr, size_t size, size_t align)
{
    WmAllocStats *s = (WmAllocStats *)user;
    (void)size;
    (void)align;
    if (ptr != NULL) {
        s->frees++;
        free(ptr);
    }
}

static void wm_step(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wm_dummy_canvas_draw(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    (void)ui;
    (void)node;
    (void)canvas;
    (void)bounds;
    (void)user;
}

typedef struct WmSubCanvasState {
    uint32_t measure_count;
} WmSubCanvasState;

static LnvMeasureResult wm_subcanvas_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    WmSubCanvasState *st = (WmSubCanvasState *)self->state;
    LnvMeasureResult m;
    if (st != NULL) st->measure_count++;
    m.size.x = fmaxf(c.min_width, fminf(80.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(40.0f, c.max_height));
    m.baseline = NAN;
    return m;
}

static uint32_t g_subcanvas_measures = 0u;
static LnvMeasureResult wm_subcanvas_measure_cnt(const LnvWidgetSelf *self, LnvConstraints c)
{
    g_subcanvas_measures++;
    return wm_subcanvas_measure(self, c);
}

static void test_builtin_groups_and_canvas_api(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, cv, btn, sub_cv, stale;
    LnvWidgetClassId sub_id = 0u;
    LnvWidgetCallbacks sub_cb;
    LnvWidgetClassDesc sub_desc;
    int64_t deadline = INT64_MAX;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CANVAS, &cv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, cv));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));

    /* Canvas defaults clip = true (RFC-0011 §6, 2026-12-09). */
    LNV_CHECK(lnv_node_get_bool(ui, cv, LNV_PROP_CLIP));

    /* lnv_ui_canvas_set_draw accepts Canvas, rejects non-Canvas, accepts NULL to clear, rejects stale. */
    LNV_CHECK_EQ_INT(lnv_ui_canvas_set_draw(ui, btn, wm_dummy_canvas_draw, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(ui, cv, wm_dummy_canvas_draw, NULL));
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(ui, cv, NULL, NULL));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CANVAS, &stale) == LNV_OK);
    lnv_node_destroy(ui, stale);
    LNV_CHECK_EQ_INT(lnv_ui_canvas_set_draw(ui, stale, wm_dummy_canvas_draw, NULL), LNV_ERR_STALE_HANDLE);
    /* lnv_node_invalidate_render ignores stale handles silently. */
    lnv_node_invalidate_render(ui, stale);

    /* Subclass of Canvas is accepted by lnv_ui_canvas_set_draw; lnv_node_invalidate_render does NOT relayout! */
    memset(&sub_cb, 0, sizeof(sub_cb));
    sub_cb.size = (uint32_t)sizeof(sub_cb);
    sub_cb.measure = wm_subcanvas_measure_cnt;
    memset(&sub_desc, 0, sizeof(sub_desc));
    sub_desc.size = (uint32_t)sizeof(sub_desc);
    sub_desc.name = "MyChartCanvas";
    sub_desc.base = "Canvas";
    sub_desc.content = LNV_CONTENT_NONE;
    sub_desc.semantic_role = LNV_ROLE_CANVAS;
    sub_desc.callbacks = &sub_cb;
    sub_desc.state_size = sizeof(WmSubCanvasState);
    sub_desc.state_align = LNV_ALIGNOF(WmSubCanvasState);
    LNV_REQUIRE(lnv_ui_register_widget(ui, &sub_desc, &sub_id) == LNV_OK);

    g_subcanvas_measures = 0u;
    LNV_REQUIRE(lnv_node_create(ui, sub_id, &sub_cv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, sub_cv));
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(ui, sub_cv, wm_dummy_canvas_draw, NULL));
    wm_step(ui, 300.0f, 200.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK(g_subcanvas_measures >= 1u);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));

    {
        uint32_t m_before = g_subcanvas_measures;
        lnv_node_invalidate_render(ui, sub_cv);
        LNV_CHECK(lnv_ui_needs_frame(ui, &deadline));
        wm_step(ui, 300.0f, 200.0f, 32 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(g_subcanvas_measures, m_before); /* no relayout triggered! */
        LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct WmMockHost {
    char clipboard[256];
    size_t clipboard_len;
    const char *ext_clip;
    size_t ext_clip_len;
    bool ime_enabled;
    uint32_t ime_calls;
    LnvRect last_caret;
} WmMockHost;

static void wm_host_set_clip_raw(WmMockHost *h, const void *bytes, size_t n)
{
    h->ext_clip = NULL;
    h->ext_clip_len = 0u;
    if (n >= sizeof(h->clipboard)) n = sizeof(h->clipboard) - 1u;
    if (n > 0u) memcpy(h->clipboard, bytes, n);
    h->clipboard[n] = '\0';
    h->clipboard_len = n;
}

static LnvResult wm_host_set_clip(void *user, const char *utf8)
{
    WmMockHost *h = (WmMockHost *)user;
    size_t n = utf8 != NULL ? strlen(utf8) : 0u;
    wm_host_set_clip_raw(h, utf8 != NULL ? utf8 : "", n);
    return LNV_OK;
}

static LnvResult wm_host_get_clip(void *user, LnvStrBuf *out)
{
    WmMockHost *h = (WmMockHost *)user;
    if (h->ext_clip != NULL) {
        return lnv_strbuf_append(out, lnv_str_make(h->ext_clip, h->ext_clip_len));
    }
    return lnv_strbuf_append(out, lnv_str_make(h->clipboard, h->clipboard_len));
}

static LnvResult wm_host_set_ime(void *user, bool enabled, LnvRect caret)
{
    WmMockHost *h = (WmMockHost *)user;
    h->ime_enabled = enabled;
    h->ime_calls++;
    h->last_caret = caret;
    return LNV_OK;
}

static void wm_push_text(LnvUi *ui, const char *s, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = t_ns;
    ev.u.text.text = s;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wm_step(ui, 400.0f, 300.0f, t_ns + LNV_NS_PER_MS);
}

static void wm_push_editing(LnvUi *ui, const char *s, int32_t cursor, int32_t sel, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = t_ns;
    ev.u.editing.text = s;
    ev.u.editing.cursor = cursor;
    ev.u.editing.selection_length = sel;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wm_step(ui, 400.0f, 300.0f, t_ns + LNV_NS_PER_MS);
}

static void wm_push_key(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = t_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wm_step(ui, 400.0f, 300.0f, t_ns + LNV_NS_PER_MS);
}

static const char *wm_node_str(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, node, prop, &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
        return v.u.str.ptr;
    }
    return "";
}

typedef struct WmTfSpy {
    uint32_t changes;
    uint32_t submits;
} WmTfSpy;

static void wm_tf_on_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)ui;
    (void)ev;
    ((WmTfSpy *)user)->changes++;
}

static void wm_tf_on_submit(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)ui;
    (void)ev;
    ((WmTfSpy *)user)->submits++;
}

static void test_textfield_edit_grapheme_ime_clipboard_undo_and_zero_alloc(void)
{
    WmAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    WmMockHost host_data;
    LnvUiHostServices host;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode root, col, tf;
    WmTfSpy spy;
    LnvSemantics sem;
    int64_t t_ms = 16;
    int64_t deadline = INT64_MAX;

    memset(&stats, 0, sizeof(stats));
    memset(&host_data, 0, sizeof(host_data));
    memset(&host, 0, sizeof(host));
    memset(&spy, 0, sizeof(spy));
    alloc.alloc = wm_alloc;
    alloc.realloc = wm_realloc;
    alloc.free = wm_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    host.size = (uint32_t)sizeof(host);
    host.user = &host_data;
    host.set_clipboard_text = wm_host_set_clip;
    host.get_clipboard_text = wm_host_get_clip;
    host.set_text_input = wm_host_set_ime;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf;
        src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    ud.text = te;
    ud.fonts = fc;
    ud.host = &host;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_PLACEHOLDER, "Type here..."));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_CHANGE, 0u, wm_tf_on_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_SUBMIT, 0u, wm_tf_on_submit, &spy, NULL));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, tf));
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;

    /* Focus enables IME and arms blink timer. */
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_TAB));
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(host_data.ime_enabled);
    LNV_CHECK(host_data.ime_calls >= 1u);

    /* Type ASCII + combining grapheme cluster "e\xCC\x81" -> one Backspace deletes entire cluster! */
    wm_push_text(ui, "Caf", t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    wm_push_text(ui, "e\xCC\x81", t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe\xCC\x81") == 0);
    wm_push_key(ui, LNV_KEY_BACKSPACE, 0u, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Caf") == 0);

    /* Undo restores "Cafe\xCC\x81", Redo re-deletes to "Caf". */
    wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe\xCC\x81") == 0);
    wm_push_key(ui, (LnvKey)'y', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Caf") == 0);

    /* Select all + Copy + End + Paste (strips newlines!). */
    wm_push_key(ui, (LnvKey)'a', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    wm_push_key(ui, (LnvKey)'c', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(host_data.clipboard, "Caf") == 0);
    (void)wm_host_set_clip(&host_data, "e\n123");
    wm_push_key(ui, LNV_KEY_END, 0u, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    wm_push_key(ui, (LnvKey)'v', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe123") == 0);

    /* IME inline composition preedit followed by commit replaces selection cleanly. */
    wm_push_editing(ui, "nihon", 5, 0, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe123") == 0); /* preedit not yet committed */
    wm_push_text(ui, "!", t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe123!") == 0);

    /* Return emits onSubmit. */
    wm_push_key(ui, LNV_KEY_RETURN, 0u, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK_EQ_U64(spy.submits, 1u);

    /* maxLength caps insertions. */
    LNV_CHECK_OK(lnv_node_set_int(ui, tf, LNV_PROP_MAX_LENGTH, 10));
    wm_push_text(ui, "ABCDEF", t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe123!AB") == 0);

    /* readOnly blocks edits while allowing semantics READ_ONLY. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, true));
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK_OK(lnv_ui_semantics(ui, tf, &sem));
    LNV_CHECK((sem.states & LNV_SEM_STATE_READ_ONLY) != 0u);
    wm_push_key(ui, LNV_KEY_BACKSPACE, 0u, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "Cafe123!AB") == 0);

    /* password hides semantic value_text and prevents clipboard copy! */
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, false));
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_PASSWORD, true));
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK_OK(lnv_ui_semantics(ui, tf, &sem));
    LNV_CHECK(sem.value_text == NULL);
    (void)wm_host_set_clip(&host_data, "untouched");
    wm_push_key(ui, (LnvKey)'a', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    wm_push_key(ui, (LnvKey)'c', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(host_data.clipboard, "untouched") == 0);

    /* Steady-state caret blink + hover performs ZERO heap allocations & ZERO frees! */
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_PASSWORD, false));
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 600;
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    {
        uint64_t a0 = stats.allocs;
        uint64_t r0 = stats.reallocs;
        uint64_t f0 = stats.frees;
        int k;
        for (k = 0; k < 10; ++k) {
            t_ms += 550;
            wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(stats.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(stats.reallocs - r0, 0u);
        LNV_CHECK_EQ_U64(stats.frees - f0, 0u);
    }

    /* Blur disables IME and stops blink timer -> returns to B-IDLE! */
    {
        LnvNode null_node = {0u};
        LNV_CHECK_OK(lnv_node_focus(ui, null_node, LNV_FOCUS_PROGRAM));
    }
    t_ms += 600;
    wm_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    LNV_CHECK(!host_data.ime_enabled);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_textfield_invalid_utf8_and_rollback(void)
{
    WmAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    WmMockHost host_data;
    LnvUiHostServices host;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode root, tf;
    WmTfSpy spy;
    int64_t t_ms = 16;

    memset(&stats, 0, sizeof(stats));
    memset(&host_data, 0, sizeof(host_data));
    memset(&host, 0, sizeof(host));
    memset(&spy, 0, sizeof(spy));
    alloc.alloc = wm_alloc;
    alloc.realloc = wm_realloc;
    alloc.free = wm_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    host.size = (uint32_t)sizeof(host);
    host.user = &host_data;
    host.set_clipboard_text = wm_host_set_clip;
    host.get_clipboard_text = wm_host_get_clip;
    host.set_text_input = wm_host_set_ime;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ud.host = &host;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_CHANGE, 0u, wm_tf_on_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));
    wm_step(ui, 300.0f, 100.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;

    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_TAB));
    wm_step(ui, 300.0f, 100.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;

    /* Initial text "orig" at end. */
    wm_push_text(ui, "orig", t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "orig") == 0);

    /*
     * Paste untrusted bytes containing:
     * - lone continuation bytes (0x80, 0xBF)
     * - truncated 4-byte UTF-8 sequence (0xF0 0x9F 0x98)
     * - overlong 2-byte and 3-byte encodings (0xC0 0xAF, 0xE0 0x80 0xAF)
     * - embedded NUL (0x00) + valid suffix "Z"
     */
    {
        static const uint8_t bad_bytes[] = {
            0x80u, 0xBFu, 0xF0u, 0x9Fu, 0x98u, 0xC0u, 0xAFu, 0xE0u, 0x80u, 0xAFu, 0x00u, (uint8_t)'Z',
        };
        const char *after;
        size_t after_len;
        wm_host_set_clip_raw(&host_data, bad_bytes, sizeof(bad_bytes));
        wm_push_key(ui, (LnvKey)'v', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
        t_ms += 16;

        after = wm_node_str(ui, tf, LNV_PROP_TEXT);
        after_len = strlen(after);
        LNV_CHECK(lnv_utf8_validate(after, after_len, NULL));
        LNV_CHECK(after_len > 4u && memcmp(after, "orig", 4u) == 0);
        LNV_CHECK(after[after_len - 1u] == 'Z');
        LNV_CHECK(strstr(after, "\xEF\xBF\xBD") != NULL);

        /* Typing at current caret appends cleanly (proves caret is in-bounds & on UTF-8 boundary). */
        wm_push_text(ui, "!", t_ms * LNV_NS_PER_MS);
        t_ms += 16;
        after = wm_node_str(ui, tf, LNV_PROP_TEXT);
        after_len = strlen(after);
        LNV_CHECK(lnv_utf8_validate(after, after_len, NULL));
        LNV_CHECK(after_len >= 2u && after[after_len - 2u] == 'Z' && after[after_len - 1u] == '!');

        /* Undo removes "!", second Undo restores exact original "orig"! */
        wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
        t_ms += 16;
        wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
        t_ms += 16;
        LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "orig") == 0);
    }

    /* maxLength truncation must happen strictly on code point boundaries (never mid-UTF-8). */
    LNV_CHECK_OK(lnv_node_set_int(ui, tf, LNV_PROP_MAX_LENGTH, 6));
    {
        /* "orig" (4 CPs) + paste "😀🎉🌍" (3 four-byte CPs) -> keeps "orig😀🎉" (6 CPs). */
        const char *emojis = "\xF0\x9F\x98\x80\xF0\x9F\x8E\x89\xF0\x9F\x8C\x8D";
        const char *res;
        wm_host_set_clip_raw(&host_data, emojis, strlen(emojis));
        wm_push_key(ui, (LnvKey)'v', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
        t_ms += 16;
        res = wm_node_str(ui, tf, LNV_PROP_TEXT);
        LNV_CHECK(lnv_utf8_validate(res, strlen(res), NULL));
        LNV_CHECK(strcmp(res, "orig\xF0\x9F\x98\x80\xF0\x9F\x8E\x89") == 0);
        wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
        t_ms += 16;
        LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "orig") == 0);
    }
    LNV_CHECK_OK(lnv_node_set_int(ui, tf, LNV_PROP_MAX_LENGTH, 0));

    /*
     * Allocation / lnv_node_set_string failure rollback:
     * Establish history "" -> "orig" -> "origA", then arm OOM at each step k = 0..8 during a
     * paste. Every failed attempt must keep text == "origA", emit no CHANGE, keep caret at end
     * of "origA", and push no empty undo slot (single Ctrl+Z still returns to "orig").
     */
    wm_push_text(ui, "A", t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "origA") == 0);
    {
        uint64_t k;
        uint32_t saw_rollback = 0u;
        for (k = 0u; k < 8u; ++k) {
            uint32_t changes_before = spy.changes;
            LnvEvent ev;
            wm_host_set_clip_raw(&host_data, "ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ", 48u);
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            ev.u.key.key = (LnvKey)'v';
            ev.u.key.mods = LNV_MOD_PRIMARY;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));

            stats.fail_countdown = k;
            stats.fail_armed = true;
            {
                LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                fi.width = 300.0f;
                fi.height = 100.0f;
                fi.content_scale = 1.0f;
                fi.time_ns = (t_ms + 1) * LNV_NS_PER_MS;
                (void)lnv_ui_begin_frame(ui, &fi);
                (void)lnv_ui_update(ui);
            }
            stats.fail_armed = false;
            t_ms += 16;

            if (strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "origA") == 0) {
                saw_rollback++;
                LNV_CHECK_EQ_U64(spy.changes, changes_before);
                /* Verify caret is still at end and undo stack has no empty entry. */
                wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
                t_ms += 16;
                LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "orig") == 0);
                wm_push_key(ui, (LnvKey)'y', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
                t_ms += 16;
                LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "origA") == 0);
            } else {
                /* Once k is past all allocations in replace_range_, undo back to "origA". */
                wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
                t_ms += 16;
                LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "origA") == 0);
            }
        }
        LNV_CHECK(saw_rollback >= 3u);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_fonts_engine_check_and_textfield_delta_undo_limit(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te1 = NULL, *te2 = NULL;
    LnvFontCollection *fc1 = NULL, *fc2 = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_sz = 0u;
    WmMockHost host_data;
    LnvUiHostServices host;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode root, tf;
    int64_t t_ms = 16;

    memset(&host_data, 0, sizeof(host_data));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &host_data;
    host.set_clipboard_text = wm_host_set_clip;
    host.get_clipboard_text = wm_host_get_clip;
    host.set_text_input = wm_host_set_ime;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te1) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te2) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("OwnerSans", &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf;
        src.data_size = ttf_sz;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te1, &fcd, &fc1) == LNV_OK);
        LNV_REQUIRE(lnv_font_collection_create(te2, &fcd, &fc2) == LNV_OK);
    }

    /* 1. Cross-engine LnvFontCollection must be rejected by lnv_ui_create & lnv_ui_set_fonts. */
    ud.text = te1;
    ud.fonts = fc2;
    ud.host = &host;
    LNV_CHECK_EQ_INT(lnv_ui_create(ctx, &ud, &ui), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ui == NULL);

    ud.fonts = fc1;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_ui_set_fonts(ui, fc2), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_set_fonts(ui, fc1));
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));
    wm_step(ui, 300.0f, 100.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_TAB));
    wm_step(ui, 300.0f, 100.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;

    /* 2. Coalesced typing undo: contiguous inserts within 1 s merge into one step; >1 s splits. */
    wm_push_text(ui, "h", t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    wm_push_text(ui, "i", t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    wm_push_text(ui, "!", t_ms * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "hi!") == 0);

    /* Pause > 1 s -> separate undo step. */
    t_ms += 1200;
    wm_push_text(ui, "X", t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "hi!X") == 0);

    wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "hi!") == 0);
    wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "") == 0);
    wm_push_key(ui, (LnvKey)'y', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "hi!") == 0);

    /* Contiguous Backspace within 1 s also coalesces into one undo step. */
    wm_push_key(ui, LNV_KEY_BACKSPACE, 0u, t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    wm_push_key(ui, LNV_KEY_BACKSPACE, 0u, t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "h") == 0);
    wm_push_key(ui, (LnvKey)'z', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
    t_ms += 50;
    LNV_CHECK(strcmp(wm_node_str(ui, tf, LNV_PROP_TEXT), "hi!") == 0);

    /* 3. Default maxLength = 65536 truncates huge pastes cleanly at 65536 code points. */
    {
        size_t big_len = 70000u;
        char *big = (char *)malloc(big_len + 1u);
        const char *res;
        LNV_REQUIRE(big != NULL);
        memset(big, 'a', big_len);
        big[big_len] = '\0';
        LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, ""));
        wm_step(ui, 300.0f, 100.0f, t_ms * LNV_NS_PER_MS);
        t_ms += 50;
        host_data.ext_clip = big;
        host_data.ext_clip_len = big_len;
        wm_push_key(ui, (LnvKey)'v', LNV_MOD_PRIMARY, t_ms * LNV_NS_PER_MS);
        t_ms += 50;
        host_data.ext_clip = NULL;
        host_data.ext_clip_len = 0u;
        res = wm_node_str(ui, tf, LNV_PROP_TEXT);
        LNV_CHECK_EQ_U64(strlen(res), 65536u);
        free(big);
    }

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc2);
    lnv_font_collection_release(fc1);
    free(ttf);
    lnv_text_engine_destroy(te2);
    lnv_text_engine_destroy(te1);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_widgets_media) = {
    {"ui.widgets.media.builtin_groups_and_canvas_api", test_builtin_groups_and_canvas_api},
    {"ui.widgets.media.textfield_edit_grapheme_ime_clipboard_undo_and_zero_alloc",
     test_textfield_edit_grapheme_ime_clipboard_undo_and_zero_alloc},
    {"ui.widgets.media.textfield_invalid_utf8_and_rollback", test_textfield_invalid_utf8_and_rollback},
    {"ui.widgets.media.fonts_engine_check_and_textfield_delta_undo_limit",
     test_fonts_engine_check_and_textfield_delta_undo_limit},
};
LNV_TEST_SUITE_COUNT(ui_widgets_media);
