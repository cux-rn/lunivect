/*
 * Lunivect UI Pro tests - TextArea & semantic text geometry queries (T5-UI-05, RFC-0023).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/ui_pro.h"
#include "lunivect/core/job.h"
#include "ui_internal.h"
#include "widgets/widget_text_edit_common.h"

#include <float.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ProAllocStats_ {
    int64_t live_allocs;
    int64_t total_allocs;
    size_t total_alloc_bytes;
    int64_t fail_after; /* < 0: disabled; 0: fail next alloc; > 0: countdown */
    bool fail_once;     /* only that one, not all after it */
} ProAllocStats_;

static void *pro_alloc_(void *user, size_t size, size_t align)
{
    ProAllocStats_ *s = (ProAllocStats_ *)user;
    LNV_UNUSED(align);
    if (s->fail_after == 0) {
        if (s->fail_once) s->fail_after = -1;
        return NULL;
    }
    if (s->fail_after > 0) --s->fail_after;
    s->live_allocs++;
    s->total_allocs++;
    s->total_alloc_bytes += size;
    return malloc(size == 0u ? 1u : size);
}

static void *pro_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    ProAllocStats_ *s = (ProAllocStats_ *)user;
    LNV_UNUSED(old_size);
    LNV_UNUSED(align);
    if (s->fail_after == 0) {
        if (s->fail_once) s->fail_after = -1;
        return NULL;
    }
    if (s->fail_after > 0) --s->fail_after;
    s->total_alloc_bytes += new_size;
    return realloc(ptr, new_size == 0u ? 1u : new_size);
}

static void pro_free_(void *user, void *ptr, size_t size, size_t align)
{
    ProAllocStats_ *s = (ProAllocStats_ *)user;
    LNV_UNUSED(size);
    LNV_UNUSED(align);
    if (ptr != NULL) {
        s->live_allocs--;
        free(ptr);
    }
}

typedef struct ProFx_ {
    ProAllocStats_ stats;
    LnvAllocator alloc;
    LnvContext *ctx;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    uint8_t *ttf;
    LnvGpuDevice *dev; /* only with pro_fx_init_gpu_, and if this machine has one */
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvNode root;
} ProFx_;

static bool pro_fx_init_all_(ProFx_ *f, const LnvUiHostServices *host, bool with_text, bool with_gpu)
{
    LnvUiDesc udesc = lnv_ui_desc_default();
    LnvContextDesc cdesc = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->stats.fail_after = -1;
    f->alloc = lnv_allocator_init();
    f->alloc.user = &f->stats;
    f->alloc.alloc = pro_alloc_;
    f->alloc.realloc = pro_realloc_;
    f->alloc.free = pro_free_;
    cdesc.allocator = &f->alloc;
    if (lnv_context_create(&cdesc, &f->ctx) != LNV_OK) return false;
    if (with_text) {
        size_t ttf_size = 0u;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        if (lnv_text_engine_create(f->ctx, NULL, &f->te) != LNV_OK) {
            lnv_context_destroy(f->ctx);
            return false;
        }
        f->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
        if (f->ttf == NULL || ttf_size == 0u) {
            lnv_text_engine_destroy(f->te);
            lnv_context_destroy(f->ctx);
            return false;
        }
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = f->ttf;
        src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        if (lnv_font_collection_create(f->te, &fcd, &f->fc) != LNV_OK) {
            free(f->ttf);
            lnv_text_engine_destroy(f->te);
            lnv_context_destroy(f->ctx);
            return false;
        }
        udesc.text = f->te;
        udesc.fonts = f->fc;
    }
    if (with_gpu) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        gd.backend = LNV_GPU_BACKEND_AUTO;
        if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK) f->dev = NULL;
        if (f->dev != NULL && lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) f->r2d = NULL;
        udesc.render2d = f->r2d;
    }
    udesc.host = host;
    if (lnv_ui_create(f->ctx, &udesc, &f->ui) != LNV_OK) {
        if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
        if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
        if (f->fc != NULL) lnv_font_collection_release(f->fc);
        if (f->ttf != NULL) free(f->ttf);
        if (f->te != NULL) lnv_text_engine_destroy(f->te);
        lnv_context_destroy(f->ctx);
        return false;
    }
    if (lnv_ui_register_builtin_widgets(
            f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) != LNV_OK) {
        lnv_ui_destroy(f->ui);
        if (f->fc != NULL) lnv_font_collection_release(f->fc);
        if (f->ttf != NULL) free(f->ttf);
        if (f->te != NULL) lnv_text_engine_destroy(f->te);
        lnv_context_destroy(f->ctx);
        return false;
    }
    f->root = lnv_ui_root(f->ui);
    return f->root.id != 0u;
}

static bool pro_fx_init_host_text_(ProFx_ *f, const LnvUiHostServices *host, bool with_text)
{
    return pro_fx_init_all_(f, host, with_text, false);
}

static bool pro_fx_init_(ProFx_ *f)
{
    return pro_fx_init_host_text_(f, NULL, false);
}

static void pro_fx_destroy_(ProFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->fc != NULL) lnv_font_collection_release(f->fc);
    if (f->ttf != NULL) free(f->ttf);
    if (f->te != NULL) lnv_text_engine_destroy(f->te);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    f->ui = NULL;
    f->r2d = NULL;
    f->dev = NULL;
    f->fc = NULL;
    f->ttf = NULL;
    f->te = NULL;
    f->ctx = NULL;
}

static void test_pro_text_area_edit_undo_utf8(void)
{
    ProFx_ f;
    LnvNode ta = {0};
    char buf[128];
    size_t len = 0u, written = 0u;
    LnvTextRange rng = {0u, 0u};
    const char invalid_utf8[5] = {'a', (char)0xFFu, 'b', '\n', 'c'};

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, ta) == LNV_OK);

    /* Set text + invalid UTF-8 sanitization (0xFF -> U+FFFD = EF BF BD). */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, invalid_utf8, sizeof(invalid_utf8)));
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &len));
    LNV_CHECK(len == 7u);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(written == 7u);
    LNV_CHECK(memcmp(buf, "a\xEF\xBF\xBD" "b\nc", 7u) == 0);

    /* Reject non-codepoint boundary selection (inside 3-byte U+FFFD). */
    rng.start_byte = 2u;
    rng.end_byte = 2u;
    LNV_CHECK(lnv_text_area_set_selection(f.ui, ta, rng) == LNV_ERR_INVALID_ARGUMENT);

    /* Valid replace_range + undo + redo. */
    rng.start_byte = 1u;
    rng.end_byte = 4u; /* replaces U+FFFD with "XYZ" */
    LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, "XYZ", 3u));
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "aXYZb\nc") == 0);

    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
    LNV_CHECK(rng.start_byte == 4u && rng.end_byte == 4u);

    LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(memcmp(buf, "a\xEF\xBF\xBD" "b\nc", 7u) == 0);

    LNV_CHECK_OK(lnv_text_area_redo(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "aXYZb\nc") == 0);

    /* maxLength truncation on code-point boundary. */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, ta, LNV_PROP_MAX_LENGTH, 4));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "12\xE4\xB8\xAD" "345", 8u));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "12\xE4\xB8\xAD" "3") == 0);

    LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, ta, 0u));
    LNV_CHECK(lnv_text_area_scroll_to_line(f.ui, ta, 99u) == LNV_ERR_INVALID_ARGUMENT);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_semantic_text_queries_and_password(void)
{
    ProFx_ f;
    LnvNode ta = {0}, tf = {0};
    LnvSemanticId ta_sid, tf_sid;
    uint32_t s = 0u, e = 0u, total = 0u, hit = 0u;
    LnvRect rects[4];
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, tf, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "secret123"));

    ta_sid = lnv_semantic_id_node(ta);
    tf_sid = lnv_semantic_id_node(tf);

    /* Empty TextArea at offset 0 -> [0, 0). */
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, ta_sid, 0u, 0u, &s, &e));
    LNV_CHECK(s == 0u && e == 0u);

    /* Multi-line TextArea unit queries + layout rects + hit test. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "alpha\nbeta", 10u));
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f.ui));

    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, ta_sid, 1u, 2u, &s, &e));
    LNV_CHECK(s == 0u && e == 6u);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, ta_sid, 1u, 10u, &s, &e));
    LNV_CHECK(s == 6u && e == 10u);

    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, ta_sid, 0u, 10u, rects, 4u, &total));
    LNV_CHECK(total >= 1u);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, ta_sid, 2u, 2u, rects, 4u, &total));
    LNV_CHECK(total == 0u);

    /* Out-of-bounds hit test returns LNV_ERR_INVALID_ARGUMENT. */
    LNV_CHECK(lnv_ui_semantic_text_hit_test(f.ui, ta_sid, lnv_vec2(-10.0f, -10.0f), &hit) ==
              LNV_ERR_INVALID_ARGUMENT);

    /* Password field invariants: masked value_text exposes no boundaries (0..0), rects <= 1, hit_test -> 0. */
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, tf_sid, 0u, 0u, &s, &e));
    LNV_CHECK(s == 0u && e == 0u);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, tf_sid, 1u, 0u, &s, &e));
    LNV_CHECK(s == 0u && e == 0u);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, tf_sid, 0u, 0u, rects, 4u, &total));
    LNV_CHECK(total <= 1u);
    {
        LnvSemanticInfo info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, tf_sid, &info));
        if (info.bounds_dip.w > 2.0f && info.bounds_dip.h > 2.0f) {
            LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(
                f.ui, tf_sid,
                lnv_vec2(info.bounds_dip.x + info.bounds_dip.w * 0.5f,
                         info.bounds_dip.y + info.bounds_dip.h * 0.5f),
                &hit));
            LNV_CHECK(hit == 0u);
        }
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_text_area_undo_over_budget_clears_history(void)
{
    ProFx_ f;
    LnvNode ta = {0};
    char buf[1024];
    size_t len = 0u, written = 0u;
    LnvTextRange rng = {0u, 0u};
    char big[256];
    LNV_REQUIRE(pro_fx_init_(&f));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    LNV_CHECK_OK(lnv_text_area_set_undo_budget_for_test_(f.ui, ta, 64u));

    /* Push one undoable edit within budget. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "alpha", 5u));
    rng.start_byte = 5u;
    rng.end_byte = 5u;
    LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, "beta", 4u));

    /* Large insert exceeding undo budget (256 + 2 > 64) must clear undo history. */
    memset(big, 'x', sizeof(big));
    rng.start_byte = 0u;
    rng.end_byte = 9u;
    LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, big, sizeof(big)));

    /* Over-budget delete exceeding undo budget: must succeed and clear history. */
    rng.start_byte = 0u;
    rng.end_byte = 200u;
    LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, "", 0u));

    /* Undo must be a clean no-op leaving document unchanged (no OOB / crash under ASan). */
    LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &len));
    LNV_CHECK(len == 56u);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(written == 56u && buf[0] == 'x');

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct TaOomEvCount_ {
    uint32_t change_count;
    uint32_t sel_count;
} TaOomEvCount_;

static void ta_oom_on_event_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TaOomEvCount_ *c = (TaOomEvCount_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_CHANGE) ++c->change_count;
    if (ev->type == LNV_UI_EVENT_SELECTION_CHANGE) ++c->sel_count;
}

static void test_pro_text_area_oom_atomic_rollback(void)
{
    ProFx_ f;
    LnvNode ta = {0};
    TaOomEvCount_ evc = {0u, 0u};
    LnvTextRange rng = {0u, 0u};
    char buf[64];
    size_t len = 0u, written = 0u;
    int64_t fail_step;
    bool saw_oom = false;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    LNV_CHECK_OK(lnv_node_on(f.ui, ta, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, ta_oom_on_event_, &evc, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, ta, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, ta_oom_on_event_, &evc, NULL));

    /* Sweep fail_after from 0..4 so both sanitize/undo/gap-buffer OOMs are exercised. */
    for (fail_step = 0; fail_step <= 4; ++fail_step) {
        char payload[128];
        LnvResult r;
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "base", 4u));
        rng.start_byte = 4u;
        rng.end_byte = 4u;
        LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, "12", 2u));
        rng.start_byte = 1u;
        rng.end_byte = 3u;
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, rng));

        evc.change_count = 0u;
        evc.sel_count = 0u;
        memset(payload, 'A', sizeof(payload));
        f.stats.fail_after = fail_step;
        r = lnv_text_area_replace_range(f.ui, ta, rng, payload, sizeof(payload));
        f.stats.fail_after = -1;

        if (r == LNV_ERR_OUT_OF_MEMORY) {
            saw_oom = true;
            /* Document, selection, and undo stack must be completely untouched, with zero events. */
            LNV_CHECK(evc.change_count == 0u && evc.sel_count == 0u);
            LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
            LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &len));
            LNV_CHECK(len == 6u);
            LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
            LNV_CHECK(written == 6u && strcmp(buf, "base12") == 0);
            LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
            LNV_CHECK(rng.start_byte == 1u && rng.end_byte == 3u);
            /* Undo from the pre-OOM edit ("base12" -> "base") must still work! */
            LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
            LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
            LNV_CHECK(written == 4u && strcmp(buf, "base") == 0);
        }
    }
    LNV_CHECK(saw_oom);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_text_area_gap_buffer_16mib(void)
{
    ProFx_ f;
    LnvNode ta = {0};
    const size_t doc_size = 16u << 20;
    char *doc = (char *)malloc(doc_size);
    size_t i, mid, len = 0u;
    size_t alloc_before, alloc_after, alloc_delta;

    LNV_REQUIRE(doc != NULL);
    for (i = 0u; i < doc_size; ++i) {
        doc[i] = ((i & 63u) == 63u) ? '\n' : 'a';
    }

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, doc, doc_size));
    free(doc);

    /* Measure total allocated bytes for 100 single-char inserts in the middle of 16 MiB doc. */
    mid = doc_size / 2u;
    alloc_before = f.stats.total_alloc_bytes;
    for (i = 0u; i < 100u; ++i) {
        LnvTextRange rng = {(uint32_t)(mid + i), (uint32_t)(mid + i)};
        LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, "Z", 1u));
    }
    alloc_after = f.stats.total_alloc_bytes;
    alloc_delta = alloc_after - alloc_before;
    LNV_CHECK(alloc_delta < (1u << 20));

    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &len));
    LNV_CHECK(len == doc_size + 100u);
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct CbTestModel_ {
    LnvListModel base;
    uint32_t count;
} CbTestModel_;

static uint32_t cb_model_count_(const LnvListModel *m)
{
    return ((const CbTestModel_ *)m)->count;
}

static const LnvListModelVtbl k_cb_model_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    cb_model_count_,
    NULL, NULL, NULL, NULL, NULL
};

static LnvResult cb_format_item_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(m);
    if (index == 0u) return lnv_strbuf_append_cstr(out, "ModelZero");
    return lnv_strbuf_append_cstr(out, "ModelOther");
}

static void pro_step_frame_(LnvUi *ui, float w, float h, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void cb_count_ev_(LnvUi *ui, LnvUiEvent *ev, void *user);

static void test_pro_combo_box_items_model_popup(void)
{
    ProFx_ f;
    LnvNode cb = {0};
    const char *items[3] = {"Apple", "Banana", "Cherry"};
    const char *bad_items[1] = {"\xFF"};
    LnvSemanticInfo info = lnv_semantic_info_init();
    bool is_open = false;
    int32_t sel = -1;
    LnvEvent kev;
    CbTestModel_ model;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));

    LNV_CHECK(lnv_combo_box_set_items(f.ui, cb, bad_items, 1u) == LNV_ERR_INVALID_DATA);
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, items, 3u));

    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    is_open = lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN);
    LNV_CHECK(is_open);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &info));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_EXPANDED) != 0u);

    /* Focus ComboBox and navigate with Down (highlight only when open) + Esc (keeps pre-open -1). */
    pro_step_frame_(f.ui, 800.0f, 600.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_TAB));
    memset(&kev, 0, sizeof(kev));
    kev.type = LNV_EVENT_KEY_DOWN;
    kev.u.key.key = LNV_KEY_DOWN;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
    pro_step_frame_(f.ui, 800.0f, 600.0f, 2000000LL);
    sel = lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX);
    LNV_CHECK(sel == -1);
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).sub_id == 2u);

    kev.u.key.key = LNV_KEY_ESCAPE;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
    pro_step_frame_(f.ui, 800.0f, 600.0f, 3000000LL);
    is_open = lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN);
    LNV_CHECK(!is_open);
    sel = lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX);
    LNV_CHECK(sel == -1);

    /* Model binding replaces items cleanly. */
    model.base.vtbl = &k_cb_model_vtbl_;
    model.count = 2u;
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &model.base, cb_format_item_, NULL));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, NULL, 0u));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct CbGrowModel_ {
    LnvListModel base;
    uint32_t count;
    LnvListModelChangedFn on_change;
    void *user;
} CbGrowModel_;

static uint32_t cb_grow_count_(const LnvListModel *m)
{
    return ((const CbGrowModel_ *)m)->count;
}

static LnvResult cb_grow_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    ((CbGrowModel_ *)m)->on_change = fn;
    ((CbGrowModel_ *)m)->user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void cb_grow_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((CbGrowModel_ *)m)->on_change = NULL;
}

static LnvResult cb_grow_format_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(m);
    return lnv_strbuf_appendf(out, "row %u", (unsigned)index);
}

static void cb_grow_to_(CbGrowModel_ *m, uint32_t count, LnvListChangeKind kind)
{
    LnvListChange ch;
    memset(&ch, 0, sizeof(ch));
    ch.kind = kind;
    if (kind == LNV_LIST_CHANGE_INSERT) {
        ch.index = m->count;
        ch.count = count - m->count;
    }
    m->count = count;
    if (m->on_change != NULL) m->on_change(m->user, &ch);
}

static bool cb_shows_(LnvUi *ui, LnvNode cb, const char *text)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    if (lnv_ui_semantic_info(ui, lnv_semantic_id_node(cb), &info) != LNV_OK) return false;
    return strcmp(info.base.value_text != NULL ? info.base.value_text : "", text) == 0;
}

/* KI-2000. selectedIndex and `text` can be there before the items. */
static void test_pro_combo_box_selection_before_items(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    int editable;
    for (editable = 0; editable < 2; ++editable) {
        LnvListModelVtbl vt = k_cb_model_vtbl_;
        CbGrowModel_ m, second;
        ProFx_ f;
        LnvNode a = {0u}, b = {0u};
        LnvEvent kev;
        uint32_t changes = 0u;
        vt.count = cb_grow_count_;
        vt.subscribe = cb_grow_subscribe_;
        vt.unsubscribe = cb_grow_unsubscribe_;
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        second = m;
        second.count = 9u;
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &a) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &b) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, a));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, b));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, a, LNV_PROP_EDITABLE, editable != 0));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, b, LNV_PROP_EDITABLE, editable != 0));
        LNV_CHECK_OK(lnv_node_on(f.ui, a, LNV_UI_EVENT_CHANGE, 0u, cb_count_ev_, &changes, NULL));

        /* An array; Escape in the empty box forgets nothing. */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, a, LNV_PROP_SELECTED_INDEX, 2));
        LNV_CHECK(cb_shows_(f.ui, a, ""));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, a, LNV_FOCUS_TAB));
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, a, true));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 2000000LL);
        memset(&kev, 0, sizeof(kev));
        kev.type = LNV_EVENT_KEY_DOWN;
        kev.u.key.key = LNV_KEY_ESCAPE;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 3000000LL);
        LNV_CHECK(!lnv_node_get_bool(f.ui, a, LNV_PROP_OPEN));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, a, LNV_PROP_SELECTED_INDEX), 2);
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, a, NULL, 0u));
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, a, k_items, 1u)); /* not that one yet */
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, a, LNV_PROP_SELECTED_INDEX), 2);
        LNV_CHECK(cb_shows_(f.ui, a, ""));
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, a, true)); /* opened too early; Escape comes when they are there */
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, a, k_items, 3u));
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 4000000LL);
        LNV_CHECK(!lnv_node_get_bool(f.ui, a, LNV_PROP_OPEN));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, a, LNV_PROP_SELECTED_INDEX), 2);
        LNV_CHECK(cb_shows_(f.ui, a, "blue"));
        if (editable != 0) LNV_CHECK(strcmp(lnv_node_get_string(f.ui, a, LNV_PROP_TEXT, NULL), "blue") == 0);
        LNV_CHECK_EQ_U64(changes, 0u); /* it is what the application has set */
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, a, k_items, 2u)); /* gone: that is not waited for */
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, a, LNV_PROP_SELECTED_INDEX), -1);
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, a, k_items, 3u));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, a, LNV_PROP_SELECTED_INDEX), -1);

        /* A model that gets its rows later */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, b, LNV_PROP_SELECTED_INDEX, 4));
        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, b, &m.base, cb_grow_format_, NULL));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, b, LNV_PROP_SELECTED_INDEX), 4);
        cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, b, LNV_PROP_SELECTED_INDEX), 4);
        LNV_CHECK(cb_shows_(f.ui, b, ""));
        cb_grow_to_(&m, 5u, editable != 0 ? LNV_LIST_CHANGE_INSERT : LNV_LIST_CHANGE_RESET);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, b, LNV_PROP_SELECTED_INDEX), 4);
        LNV_CHECK(cb_shows_(f.ui, b, "row 4"));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, b, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK(cb_shows_(f.ui, b, "row 1"));
        /* Other data: a selection in the old ones means nothing there. */
        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, b, &second.base, cb_grow_format_, NULL));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, b, LNV_PROP_SELECTED_INDEX), -1);
        LNV_CHECK(cb_shows_(f.ui, b, ""));
        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, b, NULL, NULL, NULL));

        if (editable != 0) {
            LNV_CHECK_OK(lnv_node_set_string(f.ui, b, LNV_PROP_TEXT, "row 7")); /* no rows at all now */
            LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, b, &second.base, cb_grow_format_, NULL));
            LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, b, LNV_PROP_SELECTED_INDEX), 7);
            LNV_CHECK(cb_shows_(f.ui, b, "row 7"));
            LNV_CHECK_OK(lnv_node_set_string(f.ui, b, LNV_PROP_TEXT, "mine"));
            LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, b, LNV_PROP_SELECTED_INDEX), -1);
        }
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

/* An editable box whose items come while somebody is typing, or row by row, or without memory */
static void test_pro_combo_box_text_and_late_items(void)
{
    static char big[3000]; /* a name that needs more memory than the others */
    const char *k_items[3] = {"red", "green", big};
    LnvListModelVtbl vt = k_cb_model_vtbl_;
    CbGrowModel_ m;
    ProFx_ f;
    LnvNode typed = {0u}, rows = {0u}, poor = {0u};
    LnvEvent ev;
    uint32_t n;
    int64_t at;
    int refused = 0;
    memset(big, 'b', sizeof(big) - 1u);
    vt.count = cb_grow_count_;
    vt.subscribe = cb_grow_subscribe_;
    vt.unsubscribe = cb_grow_unsubscribe_;
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &vt;
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &typed) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &rows) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &poor) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, typed));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, rows));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, poor));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, typed, LNV_PROP_EDITABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, rows, LNV_PROP_EDITABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, poor, LNV_PROP_EDITABLE, true));

    /* The text of the application is that of an item; the one that is being typed is not. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, typed, LNV_PROP_TEXT, "red"));
    pro_step_frame_(f.ui, 800.0f, 600.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, typed, LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.u.text.text = "green";
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 800.0f, 600.0f, 2000000LL);
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, typed, k_items, 3u));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, typed, LNV_PROP_SELECTED_INDEX), -1);
    LNV_CHECK(strstr(lnv_node_get_string(f.ui, lnv_node_first_child(f.ui, typed), LNV_PROP_TEXT, NULL), "green") != NULL);

    LNV_CHECK_OK(lnv_node_set_string(f.ui, rows, LNV_PROP_TEXT, "row 3"));
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, rows, &m.base, cb_grow_format_, NULL));
    for (n = 1u; n <= 6u; ++n) {
        cb_grow_to_(&m, n, LNV_LIST_CHANGE_INSERT);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, rows, LNV_PROP_SELECTED_INDEX), n >= 4u ? 3 : -1);
        LNV_CHECK(cb_shows_(f.ui, rows, "row 3"));
    }
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, rows, NULL, NULL, NULL));

    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, poor, k_items, 3u));
    for (at = 0; at < 8; ++at) {
        LnvResult r;
        LNV_CHECK_OK(lnv_node_set_int(f.ui, poor, LNV_PROP_SELECTED_INDEX, 0));
        f.stats.fail_after = at;
        r = lnv_node_set_int(f.ui, poor, LNV_PROP_SELECTED_INDEX, 2);
        f.stats.fail_after = -1;
        if (r == LNV_OK) break;
        refused++;
        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, poor, LNV_PROP_SELECTED_INDEX), 0);
        LNV_CHECK(cb_shows_(f.ui, poor, "red"));
    }
    LNV_CHECK(refused > 0);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* A box whose selectedIndex and text have two-way bindings to `i` and `t` */
typedef struct CbBound_ {
    ProFx_ f;
    LnvStore *store;
    LnvNode cb;
    int64_t now;
    int said; /* how often a screen reader was told of a new value */
} CbBound_;

static void cb_bound_set_(CbBound_ *b, const char *path, int32_t i, const char *t)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = t != NULL ? LNV_VALUE_STRING : LNV_VALUE_INT32;
    if (t != NULL) {
        v.u.str.ptr = t;
        v.u.str.len = strlen(t);
    } else {
        v.u.i = i;
    }
    LNV_CHECK_OK(lnv_store_set(b->store, path, &v));
}

static void cb_bound_step_(CbBound_ *b)
{
    b->now += 1000000LL;
    pro_step_frame_(b->f.ui, 800.0f, 600.0f, b->now);
}

static void cb_bound_bind_(CbBound_ *b, LnvPropId prop, const char *path)
{
    LnvBindingDesc bd = lnv_binding_desc_default();
    bd.model = lnv_store_model(b->store);
    bd.path = path;
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(b->f.ui, b->cb, prop, &bd, NULL));
}

static bool cb_bound_open_(CbBound_ *b, int32_t i, const char *t)
{
    memset(b, 0, sizeof(*b));
    if (!pro_fx_init_(&b->f)) return false;
    if (lnv_store_create(b->f.ctx, NULL, &b->store) != LNV_OK) return false;
    cb_bound_set_(b, "i", i, NULL);
    cb_bound_set_(b, "t", 0, t);
    if (lnv_node_create(b->f.ui, LNV_WIDGET_COMBO_BOX, &b->cb) != LNV_OK) return false;
    return lnv_node_append(b->f.ui, b->f.root, b->cb) == LNV_OK;
}

static void cb_bound_close_(CbBound_ *b)
{
    lnv_node_destroy(b->f.ui, b->cb);
    lnv_store_destroy(b->store);
    pro_fx_destroy_(&b->f);
    LNV_CHECK(b->f.stats.live_allocs == 0);
}

static void cb_bound_event_(CbBound_ *b, LnvEventType type, const char *text, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    if (type == LNV_EVENT_TEXT_INPUT) ev.u.text.text = text;
    else if (type == LNV_EVENT_TEXT_EDITING) {
        ev.u.editing.text = text;
        ev.u.editing.cursor = (int32_t)strlen(text);
    } else ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(b->f.ui, &ev));
    cb_bound_step_(b);
}

/* What the box shows, what is selected, and what the model has */
static void cb_bound_is_(CbBound_ *b, int line, const char *shown, int32_t index, int32_t i, const char *t)
{
    LnvUi *ui = b->f.ui;
    const LnvNode field = lnv_node_first_child(ui, b->cb);
    const char *in_field = field.id != 0u ? lnv_node_get_string(ui, field, LNV_PROP_TEXT, NULL) : shown;
    LnvValue vi, vt;
    memset(&vi, 0, sizeof(vi));
    memset(&vt, 0, sizeof(vt));
    LNV_CHECK_OK(lnv_store_get(b->store, "i", &vi));
    LNV_CHECK_OK(lnv_store_get(b->store, "t", &vt));
    if (!cb_shows_(ui, b->cb, shown) || strcmp(in_field, shown) != 0 ||
        lnv_node_get_int(ui, b->cb, LNV_PROP_SELECTED_INDEX) != index || vi.u.i != i || vt.u.str.len != strlen(t) ||
        memcmp(vt.u.str.ptr, t, strlen(t)) != 0) {
        lnv_test_failf(__FILE__, line, "expected \"%s\", %d, the model %d and \"%s\"; the field has \"%s\", selectedIndex is %d, the model has %d and \"%.*s\"",
                       shown, (int)index, (int)i, t, in_field, (int)lnv_node_get_int(ui, b->cb, LNV_PROP_SELECTED_INDEX),
                       (int)vi.u.i, (int)vt.u.str.len, vt.u.str.ptr);
    }
}

#define CB_IS(shown, index, i, t) cb_bound_is_(&b, __LINE__, shown, index, i, t)

/* `user`: where the name is; NULL there: no memory */
static LnvResult cb_named_format_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    LNV_UNUSED(m);
    if (*(const char **)user == NULL) return LNV_ERR_OUT_OF_MEMORY;
    return lnv_strbuf_appendf(out, "%s %u, a name that is too long for a buffer in the structure", *(const char **)user, (unsigned)index);
}

/* The order in which the properties and the items come does not lose anything. */
static void test_pro_combo_box_bound_and_late_items(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    static const char *const k_other[] = {"rot", "gruen", "blau"};
    static CbBound_ b;
    int k;
    /* Nothing is selected, and the model says so: that is no reason to clear the text. */
    for (k = 0; k < 2; ++k) {
        LNV_REQUIRE(cb_bound_open_(&b, -1, "custom"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        if (k == 1) LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        CB_IS("custom", -1, -1, "custom");
        cb_bound_set_(&b, "t", 0, "other");
        cb_bound_set_(&b, "i", -1, NULL);
        cb_bound_step_(&b);
        CB_IS("other", -1, -1, "other");
        cb_bound_close_(&b);
    }
    /* `editable` changes while selectedIndex waits for its item. */
    LNV_REQUIRE(cb_bound_open_(&b, 2, "pink"));
    cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 1u));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    cb_bound_step_(&b);
    CB_IS("", 2, 2, "pink");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    CB_IS("blue", 2, 2, "pink");
    cb_bound_close_(&b);
    LNV_REQUIRE(cb_bound_open_(&b, 2, "pink"));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
    cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    CB_IS("pink", 2, 2, "pink");
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false)); /* now only selectedIndex counts */
    cb_bound_step_(&b);
    CB_IS("blue", 2, 2, "pink");
    cb_bound_close_(&b);
    LNV_REQUIRE(cb_bound_open_(&b, -1, "pink"));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false));
    cb_bound_set_(&b, "t", 0, "cyan"); /* not shown now, but it is the text */
    cb_bound_step_(&b);
    CB_IS("", -1, -1, "cyan");
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    CB_IS("cyan", -1, -1, "cyan");
    cb_bound_close_(&b);
    /* `filterable` has made the field already. */
    LNV_REQUIRE(cb_bound_open_(&b, -1, "blue"));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
    cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
    cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    cb_bound_step_(&b);
    CB_IS("blue", -1, -1, "blue");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    cb_bound_step_(&b);
    CB_IS("blue", 2, 2, "blue");
    cb_bound_close_(&b);
    /* An input method is composing; the user has typed, but takes it back with Escape; Enter in a filter that finds nothing. */
    for (k = 0; k < 4; ++k) {
        LNV_REQUIRE(cb_bound_open_(&b, 2, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, k == 3 ? LNV_PROP_FILTERABLE : LNV_PROP_EDITABLE, true));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        if (k < 2) cb_bound_event_(&b, LNV_EVENT_TEXT_EDITING, "ni", 0u);
        else cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        cb_bound_step_(&b);
        if (k == 0) {
            cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "NI", 0u);
            LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, lnv_node_first_child(b.f.ui, b.cb), LNV_PROP_TEXT, NULL), "NI") == 0);
        } else if (k == 1) { /* and is left without a word */
            LnvNode away = {0u};
            LNV_CHECK_OK(lnv_node_create(b.f.ui, LNV_WIDGET_BUTTON, &away));
            LNV_CHECK_OK(lnv_node_append(b.f.ui, b.f.root, away));
            LNV_CHECK_OK(lnv_node_focus(b.f.ui, away, LNV_FOCUS_TAB));
            cb_bound_step_(&b);
            CB_IS("blue", 2, 2, "");
        } else {
            cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, k == 2 ? LNV_KEY_ESCAPE : LNV_KEY_RETURN);
            CB_IS("blue", 2, 2, "");
        }
        cb_bound_close_(&b);
    }
    /* Other names for the same items: the field of a filter shows them too. */
    LNV_REQUIRE(cb_bound_open_(&b, 1, ""));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
    cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    CB_IS("green", 1, 1, "");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_other, 3u));
    CB_IS("gruen", 1, 1, "");
    cb_bound_close_(&b);
}

/* The same with a model: rows that come later, new names, and a formatter without memory */
static void test_pro_combo_box_bound_and_late_rows(void)
{
    const char *name = "row";
    char want[128];
    static CbBound_ b;
    LnvListModelVtbl vt = k_cb_model_vtbl_;
    CbGrowModel_ m;
    int64_t at;
    int k, failed = 0;
    vt.count = cb_grow_count_;
    vt.subscribe = cb_grow_subscribe_;
    vt.unsubscribe = cb_grow_unsubscribe_;
    for (k = 0; k < 3; ++k) { /* read-only, with a filter, editable */
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 2u;
        name = "row";
        LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
        if (k > 0) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, k == 1 ? LNV_PROP_FILTERABLE : LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_set_(&b, "i", 5, NULL); /* the last row stands in for it until it comes */
        cb_bound_step_(&b);
        (void)snprintf(want, sizeof(want), "row %d, a name that is too long for a buffer in the structure", 1);
        CB_IS(want, 5, 5, "");
        cb_grow_to_(&m, 6u, LNV_LIST_CHANGE_INSERT);
        (void)snprintf(want, sizeof(want), "row %d, a name that is too long for a buffer in the structure", 5);
        CB_IS(want, 5, 5, "");
        name = "line";
        cb_grow_to_(&m, 6u, LNV_LIST_CHANGE_RESET);
        if (k < 2) (void)snprintf(want, sizeof(want), "line %d, a name that is too long for a buffer in the structure", 5);
        CB_IS(want, 5, 5, ""); /* an editable box keeps the text */
        if (k == 2) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false)); /* as long as it is one */
        (void)snprintf(want, sizeof(want), "line %d, a name that is too long for a buffer in the structure", 5);
        CB_IS(want, 5, 5, "");
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    (void)snprintf(want, sizeof(want), "line %d, a name that is too long for a buffer in the structure", 2);
    for (at = 0; at < 12; ++at) {
        LnvResult r;
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 3u;
        LNV_REQUIRE(cb_bound_open_(&b, 2, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        b.f.stats.fail_after = at;
        r = lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name);
        b.f.stats.fail_after = -1;
        if (r != LNV_OK) {
            failed++;
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            CB_IS("", 2, 2, "");
            cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET); /* asked again with the next change */
            CB_IS(want, 2, 2, "");
        } else {
            LNV_CHECK(cb_shows_(b.f.ui, b.cb, want));
        }
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    LNV_CHECK(failed > 0 && failed < 12);
    /* Only the formatter finds none. */
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &vt;
    m.count = 3u;
    LNV_REQUIRE(cb_bound_open_(&b, 2, ""));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
    name = NULL;
    LNV_CHECK_EQ_INT(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name), LNV_ERR_OUT_OF_MEMORY);
    CB_IS("", 2, 2, "");
    name = "line";
    cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
    CB_IS(want, 2, 2, "");
    name = NULL;
    LNV_CHECK_EQ_INT(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1), LNV_ERR_OUT_OF_MEMORY);
    CB_IS(want, 2, 2, "");
    LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
    cb_bound_close_(&b);
}

/* The height of the open popup, which is that of its rows; 0: none is open */
static float cb_popup_height_(const CbBound_ *b)
{
    const LnvVec *all = &b->f.ui->popups;
    if (all->count == 0u) return 0.0f;
    return lnv_node_bounds(b->f.ui, LNV_VEC_AT(all, LnvUiPopupEntry_, all->count - 1u)->content).h;
}

/* The node around the text `text` below `under`, {0} if there is none. */
static LnvNode cb_around_(const LnvUi *ui, LnvNode under, const char *text)
{
    LnvNode c, hit = {0u};
    for (c = lnv_node_first_child(ui, under); c.id != 0u && hit.id == 0u; c = lnv_node_next_sibling(ui, c)) {
        const char *t = lnv_node_widget(ui, c) == LNV_WIDGET_TEXT ? lnv_node_get_string(ui, c, LNV_PROP_TEXT, NULL) : NULL;
        if (t != NULL && strcmp(t, text) == 0) return under;
        hit = cb_around_(ui, c, text);
    }
    return hit;
}

/* Whether the row with this text is the highlighted one in the popup. */
static bool cb_row_is_marked_(const CbBound_ *b, const char *text)
{
    const LnvVec *all = &b->f.ui->popups;
    LnvValue v;
    LnvNode row = {0u};
    if (all->count > 0u) row = cb_around_(b->f.ui, LNV_VEC_AT(all, LnvUiPopupEntry_, all->count - 1u)->content, text);
    LNV_CHECK(row.id != 0u);
    memset(&v, 0, sizeof(v));
    return row.id != 0u && lnv_node_get(b->f.ui, row, LNV_PROP_BACKGROUND, &v) == LNV_OK && v.type == LNV_VALUE_BRUSH &&
           v.u.brush.color.a == 48u;      /* the accent colour, thin; the selected row is thinner */
}

static float cb_corner_(const LnvUi *ui, LnvNode node)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(ui, node, LNV_PROP_CORNER_RADIUS, &v));
    LNV_CHECK(v.type == LNV_VALUE_CORNER_RADII && v.u.radii.top_left == v.u.radii.bottom_right);
    return v.u.radii.top_left;
}

/* The popup has the corners and the colours of a menu, in every theme; the list in it has none of its own (KI-2044). */
static void test_pro_combo_box_popup_looks_like_a_menu(void)
{
    static const LnvBuiltinTheme k_themes[] = {LNV_BUILTIN_THEME_LIGHT, LNV_BUILTIN_THEME_DARK, LNV_BUILTIN_THEME_HIGH_CONTRAST};
    static const char *const k_items[] = {"red", "green", "blue"};
    static CbBound_ b;
    const LnvColor8 own = lnv_color8(200u, 10u, 20u, 255u);
    uint32_t i;
    LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
    LNV_CHECK_OK(lnv_node_set_color(b.f.ui, b.cb, LNV_PROP_FOREGROUND, own));
    LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
    for (i = 0u; i < 3u; ++i) {
        LnvTheme *th = NULL;
        LnvValue sm, md, v;
        LnvNode content, row, text;
        LNV_CHECK_OK(lnv_theme_create_builtin(b.f.ctx, k_themes[i], NULL, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(b.f.ui, th));
        LNV_CHECK_OK(lnv_theme_token(th, "radius.sm", &sm)); /* a MenuItem has these */
        LNV_CHECK_OK(lnv_theme_token(th, "radius.md", &md)); /* and a Menu these */
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_combo_box_set_open(b.f.ui, b.cb, true));
        cb_bound_step_(&b);
        LNV_REQUIRE(b.f.ui->popups.count == 1u);
        content = LNV_VEC_AT(&b.f.ui->popups, LnvUiPopupEntry_, 0u)->content;
        row = cb_around_(b.f.ui, content, "green");
        LNV_REQUIRE(row.id != 0u);
        LNV_CHECK_NEAR(cb_corner_(b.f.ui, content), md.u.radii.top_left, 1e-6f);
        LNV_CHECK_NEAR(cb_corner_(b.f.ui, row), sm.u.radii.top_left, 1e-6f);
        LNV_CHECK_NEAR(cb_corner_(b.f.ui, lnv_node_parent(b.f.ui, row)), 0.0f, 1e-6f);
        text = lnv_node_first_child(b.f.ui, row);
        LNV_CHECK_OK(lnv_node_get(b.f.ui, text, LNV_PROP_FOREGROUND, &v));
        LNV_CHECK(memcmp(&v.u.color, &own, sizeof(own)) == 0);

        cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "none of them", 0u);
        LNV_REQUIRE(b.f.ui->popups.count == 1u);
        for (text = lnv_node_first_child(b.f.ui, content); text.id != 0u && lnv_node_widget(b.f.ui, text) != LNV_WIDGET_TEXT;) {
            text = lnv_node_next_sibling(b.f.ui, text);
        }
        LNV_REQUIRE(text.id != 0u);
        LNV_CHECK_OK(lnv_node_get(b.f.ui, text, LNV_PROP_FOREGROUND, &v)); /* what it says then is fainter */
        LNV_CHECK(v.u.color.r == own.r && v.u.color.g == own.g && v.u.color.a == 153u);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        LNV_CHECK(b.f.ui->popups.count == 0u);
        lnv_theme_release(th);
    }
    cb_bound_close_(&b);
}

/* The application sets another value while the popup is open or the user types: that is what Escape goes back to. */
static void test_pro_combo_box_set_while_open(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    static CbBound_ b;
    LnvListModelVtbl vt = k_cb_model_vtbl_;
    CbGrowModel_ m;
    float all_rows;
    int k;
    vt.count = cb_grow_count_;
    vt.subscribe = cb_grow_subscribe_;
    vt.unsubscribe = cb_grow_unsubscribe_;
    for (k = 0; k < 2; ++k) {      /* only a choice; with a filter */
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 4u;
        LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, k == 1));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_grow_format_, NULL));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        cb_bound_set_(&b, "i", 3, NULL);
        cb_bound_step_(&b);
        CB_IS("row 3", 3, 3, "");
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        LNV_CHECK(!lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_OPEN));
        CB_IS("row 3", 3, 3, "");
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    for (k = 0; k < 2; ++k) {      /* a text of its own; an item */
        LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        cb_bound_set_(&b, "t", 0, k == 0 ? "custom" : "blue");
        cb_bound_step_(&b);
        CB_IS(k == 0 ? "custom" : "blue", k == 0 ? -1 : 2, k == 0 ? -1 : 2, k == 0 ? "custom" : "blue");
        LNV_CHECK(!cb_row_is_marked_(&b, "red") && !cb_row_is_marked_(&b, "green") && cb_row_is_marked_(&b, "blue") == (k == 1));
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        CB_IS(k == 0 ? "custom" : "blue", k == 0 ? -1 : 2, k == 0 ? -1 : 2, k == 0 ? "custom" : "blue");
        cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);     /* closes the popup that typing opens */
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        CB_IS(k == 0 ? "custom" : "blue", k == 0 ? -1 : 2, k == 0 ? -1 : 2, k == 0 ? "custom" : "blue");
        cb_bound_close_(&b);
    }
    for (k = 0; k < 6; ++k) {      /* by its index, by its text, a text of its own; each while it is closed, and open but not focused */
        const char *text = k % 3 == 2 ? "custom" : "blue";
        const int32_t index = k % 3 == 2 ? -1 : 2;
        LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        if (k < 3) LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        else LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        if (k % 3 == 0) cb_bound_set_(&b, "i", 2, NULL);
        else cb_bound_set_(&b, "t", 0, text);
        cb_bound_step_(&b);
        CB_IS(text, index, index, text);
        if (k < 3) {
            cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
            LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, false));
        } else {
            LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        }
        cb_bound_step_(&b);
        LNV_CHECK(lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_OPEN) == (k >= 3));
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        CB_IS(text, index, index, text);
        cb_bound_close_(&b);
    }
    for (k = 0; k < 3; ++k) {      /* what the user has typed is gone, so its filter goes too: the index, the text, an unknown text */
        LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
        if (k > 0) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        if (k > 0) cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        all_rows = cb_popup_height_(&b);
        cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "re", 0u);
        LNV_CHECK(cb_popup_height_(&b) > 0.0f && cb_popup_height_(&b) < all_rows);
        if (k == 0) cb_bound_set_(&b, "i", 1, NULL);
        else cb_bound_set_(&b, "t", 0, k == 1 ? "green" : "zzz");
        cb_bound_step_(&b);
        CB_IS(k == 2 ? "zzz" : "green", k == 2 ? -1 : 1, k == 2 ? -1 : 1, k == 0 ? "red" : k == 1 ? "green" : "zzz");
        LNV_CHECK(cb_popup_height_(&b) == all_rows);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_END);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_DOWN);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
        CB_IS(k == 2 ? "red" : "blue", k == 2 ? 0 : 2, k == 2 ? 0 : 2, k == 0 ? "red" : k == 1 ? "blue" : "red");
        cb_bound_close_(&b);
    }
}

/* Escape drops what the user has not confirmed. Whatever else has changed the selection since the popup opened or the field
 * got the focus stays: rows that go, other rows, the Down key while it was closed. */
static void test_pro_combo_box_escape_keeps_the_selection(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    static CbBound_ b;
    LnvListModelVtbl vt = k_cb_model_vtbl_;
    CbGrowModel_ m, other;
    int k;
    vt.count = cb_grow_count_;
    vt.subscribe = cb_grow_subscribe_;
    vt.unsubscribe = cb_grow_unsubscribe_;
    for (k = 0; k < 4; ++k) {      /* the last row goes; the application gives other rows. Only a choice; with a filter */
        const int32_t want = k < 2 ? 2 : -1;
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 4u;
        other = m;
        LNV_REQUIRE(cb_bound_open_(&b, 3, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, k % 2 == 1));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_grow_format_, NULL));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        if (k < 2) cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
        else LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &other.base, cb_grow_format_, NULL));
        cb_bound_step_(&b);
        CB_IS(k < 2 ? "row 2" : "", want, want, "");
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_UP);         /* only the highlight */
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        LNV_CHECK(!lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_OPEN));
        CB_IS(k < 2 ? "row 2" : "", want, want, "");
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    for (k = 0; k < 2; ++k) {      /* Down selects the next item while it is closed; a box that becomes editable */
        LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, k == 0));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        if (k == 0) {
            cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_DOWN);
        } else {
            cb_bound_set_(&b, "i", 1, NULL);
            cb_bound_step_(&b);
            LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        }
        CB_IS("green", 1, 1, "red");
        cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, false));
        cb_bound_step_(&b);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        CB_IS("green", 1, 1, "red");
        cb_bound_close_(&b);
    }
    for (k = 0; k < 2; ++k) {      /* the filter goes with what has been typed */
        float all_rows;
        LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, k == 1));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        all_rows = cb_popup_height_(&b);
        cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "re", 0u);
        LNV_CHECK(cb_popup_height_(&b) < all_rows);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
        cb_bound_step_(&b);
        LNV_CHECK(cb_popup_height_(&b) == all_rows);
        cb_bound_close_(&b);
    }
    for (k = 0; k < 2; ++k) {      /* a box that can be edited no more says what is selected: by its index, by its text */
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 4u;
        LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_grow_format_, NULL));
        LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
        if (k == 0) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 2));
        else LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, "row 2"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false));
        cb_bound_step_(&b);
        LNV_CHECK(cb_shows_(b.f.ui, b.cb, "row 2"));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
}

/* The formatter and the counter of the application only read. Here they try whatever could change the box. */
typedef struct CbMeddler_ {
    LnvListModel base;       /* first: the counter gets nothing else */
    CbBound_ *b;
    uint32_t count;
    LnvListModelChangedFn on_change;
    void *user;
    bool on, busy;
    int calls, allowed;      /* `allowed`: a function did not refuse */
    int fewer_at;            /* in the so many-th call there are only `fewer` rows left, and the model says so; 0 = never */
    uint32_t fewer;
    bool sets_i;             /* and the application sets the bound index to 0 */
    int past_end;            /* a text was asked for of a row that is not there */
    bool chatty;             /* the model says in each call that all has changed */
    LnvNode popup, menu, dialog, spin; /* others of the application */
} CbMeddler_;

static void cb_meddle_(CbMeddler_ *m)
{
    static const char *const k_blue[] = {"blue"};
    LnvUi *ui = m->b->f.ui;
    const LnvNode cb = m->b->cb;
    const bool open = lnv_node_get_bool(ui, cb, LNV_PROP_OPEN);
    if (!m->on || m->busy) return;
    m->busy = true;
    m->calls++;
    m->allowed += lnv_node_set_int(ui, cb, LNV_PROP_SELECTED_INDEX, 0) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_node_set_string(ui, cb, LNV_PROP_TEXT, "a text that is too long for any buffer in a structure of ours, so it is on the heap") != LNV_ERR_PRECONDITION;
    m->allowed += lnv_node_set_bool(ui, cb, LNV_PROP_EDITABLE, !lnv_node_get_bool(ui, cb, LNV_PROP_EDITABLE)) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_node_set_bool(ui, cb, LNV_PROP_OPEN, !open) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_node_clear(ui, cb, LNV_PROP_TEXT) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_combo_box_set_open(ui, cb, !open) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_combo_box_set_items(ui, cb, k_blue, 1u) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_combo_box_set_model(ui, cb, NULL, NULL, NULL) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_node_focus(ui, m->b->f.root, LNV_FOCUS_PROGRAM) != LNV_ERR_PRECONDITION;
    m->allowed += lnv_ui_update(ui) != LNV_ERR_PRECONDITION;
    if (m->popup.id != 0u) lnv_ui_close_popup(ui, m->popup);
    if (m->spin.id != 0u) m->allowed += lnv_spin_box_set_value(ui, m->spin, 3.0) != LNV_ERR_PRECONDITION;
    if (m->menu.id != 0u) lnv_menu_close(ui, m->menu);
    if (m->dialog.id != 0u) lnv_dialog_close(ui, m->dialog, 0);
    lnv_node_destroy(ui, cb);
    m->allowed += !lnv_node_is_valid(ui, cb);
    m->busy = false;
}

static uint32_t cb_meddle_count_(const LnvListModel *model)
{
    CbMeddler_ *m = (CbMeddler_ *)(uintptr_t)model;
    cb_meddle_(m);
    return m->count;
}

static LnvResult cb_meddle_subscribe_(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    CbMeddler_ *m = (CbMeddler_ *)model;
    m->on_change = fn;
    m->user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void cb_meddle_unsubscribe_(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(token);
    ((CbMeddler_ *)model)->on_change = NULL;
}

static void cb_meddle_tell_(CbMeddler_ *m, uint32_t count, LnvListChangeKind kind)
{
    LnvListChange ch;
    memset(&ch, 0, sizeof(ch));
    ch.kind = kind;
    if (kind == LNV_LIST_CHANGE_INSERT) {
        ch.index = m->count;
        ch.count = count - m->count;
    } else if (kind == LNV_LIST_CHANGE_UPDATE) {
        ch.count = count;
    }
    m->count = count;
    if (m->on_change != NULL) m->on_change(m->user, &ch);
}

static LnvResult cb_meddle_format_(void *user, const LnvListModel *model, uint32_t index, LnvStrBuf *out)
{
    CbMeddler_ *m = (CbMeddler_ *)user;
    LNV_UNUSED(model);
    m->past_end += index >= m->count;
    cb_meddle_(m);
    if (m->fewer_at > 0 && --m->fewer_at == 0) {
        cb_meddle_tell_(m, m->fewer, LNV_LIST_CHANGE_RESET);
        if (m->sets_i) cb_bound_set_(m->b, "i", 0, NULL);
    }
    if (m->chatty) cb_meddle_tell_(m, m->count, LNV_LIST_CHANGE_RESET);
    return lnv_strbuf_appendf(out, "row %u", (unsigned)index);
}

/* `mode`: 0 = only a choice, 1 = with a filter, 2 = editable */
static bool cb_meddle_open_(CbMeddler_ *m, CbBound_ *b, int mode)
{
    static LnvListModelVtbl vt;
    vt = k_cb_model_vtbl_;
    vt.count = cb_meddle_count_;
    vt.subscribe = cb_meddle_subscribe_;
    vt.unsubscribe = cb_meddle_unsubscribe_;
    memset(m, 0, sizeof(*m));
    m->base.vtbl = &vt;
    m->b = b;
    m->count = 4u;
    if (!cb_bound_open_(b, -1, "")) return false;
    LNV_CHECK_OK(lnv_node_set_bool(b->f.ui, b->cb, LNV_PROP_FILTERABLE, mode == 1));
    LNV_CHECK_OK(lnv_node_set_bool(b->f.ui, b->cb, LNV_PROP_EDITABLE, mode == 2));
    LNV_CHECK_OK(lnv_combo_box_set_model(b->f.ui, b->cb, &m->base, cb_meddle_format_, m));
    LNV_CHECK_OK(lnv_node_focus(b->f.ui, b->cb, LNV_FOCUS_TAB));
    cb_bound_step_(b);
    return true;
}

typedef struct CbEnd_ {
    char text[64], shown[64], typed[64];
    int32_t index;
    bool open;
} CbEnd_;

static void cb_end_get_(CbBound_ *b, CbEnd_ *e)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    const LnvNode field = lnv_node_first_child(b->f.ui, b->cb);
    memset(e, 0, sizeof(*e));
    snprintf(e->text, sizeof(e->text), "%s", lnv_node_get_string(b->f.ui, b->cb, LNV_PROP_TEXT, NULL));
    if (field.id != 0u) snprintf(e->typed, sizeof(e->typed), "%s", lnv_node_get_string(b->f.ui, field, LNV_PROP_TEXT, NULL));
    LNV_CHECK_OK(lnv_ui_semantic_info(b->f.ui, lnv_semantic_id_node(b->cb), &info));
    snprintf(e->shown, sizeof(e->shown), "%s", info.base.value_text != NULL ? info.base.value_text : "");
    e->index = lnv_node_get_int(b->f.ui, b->cb, LNV_PROP_SELECTED_INDEX);
    e->open = lnv_node_get_bool(b->f.ui, b->cb, LNV_PROP_OPEN);
}

static void cb_do_(CbBound_ *b, CbMeddler_ *m, int what)
{
    LnvUi *ui = b->f.ui;
    switch (what) {
    case 0: LNV_CHECK_OK(lnv_node_set_int(ui, b->cb, LNV_PROP_SELECTED_INDEX, 1)); break;
    case 1: LNV_CHECK_OK(lnv_node_set_string(ui, b->cb, LNV_PROP_TEXT, "row 2")); break;
    case 2: cb_bound_event_(b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_DOWN); break;
    case 3: cb_bound_event_(b, LNV_EVENT_TEXT_INPUT, "row", 0u); break;
    case 4:
        cb_bound_event_(b, LNV_EVENT_TEXT_INPUT, "row 3", 0u);
        cb_bound_event_(b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
        break;
    case 5: cb_meddle_tell_(m, 5u, LNV_LIST_CHANGE_INSERT); break;
    case 6: cb_meddle_tell_(m, 4u, LNV_LIST_CHANGE_UPDATE); break;
    case 7: cb_meddle_tell_(m, 2u, LNV_LIST_CHANGE_RESET); break;
    case 8: LNV_CHECK_OK(lnv_combo_box_set_model(ui, b->cb, &m->base, cb_meddle_format_, m)); break;
    case 9: LNV_CHECK_OK(lnv_node_set_bool(ui, b->cb, LNV_PROP_EDITABLE, !lnv_node_get_bool(ui, b->cb, LNV_PROP_EDITABLE))); break;
    default: LNV_CHECK_OK(lnv_combo_box_set_open(ui, b->cb, true)); break;
    }
}

/* KI-2014. All that the formatter tries is refused, and the box ends as if it had not tried. */
static void test_pro_combo_box_formatter_only_reads(void)
{
    static CbBound_ b;
    int mode, what, first, silent = 0;
    for (mode = 0; mode < 3; ++mode) {
        for (what = 0; what <= 10; ++what) {
            for (first = 0; first < 3; ++first) {        /* nothing is selected before; a row is; the popup is open */
                CbEnd_ end[2];
                int meddling;
                for (meddling = 0; meddling < 2; ++meddling) {
                    CbMeddler_ m;
                    LNV_REQUIRE(cb_meddle_open_(&m, &b, mode));
                    m.on = meddling == 1;
                    if (first > 0) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 3));
                    if (first > 1) LNV_CHECK_OK(lnv_combo_box_set_open(b.f.ui, b.cb, true));
                    cb_bound_step_(&b);
                    cb_do_(&b, &m, what);
                    cb_bound_step_(&b);
                    m.on = false;
                    silent += meddling == 1 && m.calls == 0;
                    if (m.allowed + m.past_end > 0) {
                        lnv_test_failf(__FILE__, __LINE__, "mode %d, %d, %d: %d not refused, %d past the end", mode, what, first, m.allowed, m.past_end);
                    }
                    cb_end_get_(&b, &end[meddling]);
                    LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
                    cb_bound_close_(&b);
                }
                if (memcmp(&end[0], &end[1], sizeof(end[0])) != 0) {
                    lnv_test_failf(__FILE__, __LINE__, "mode %d, %d, %d: \"%s\" \"%s\" \"%s\" %d %d, but \"%s\" \"%s\" \"%s\" %d %d", mode, what, first,
                                   end[0].text, end[0].shown, end[0].typed, (int)end[0].index, end[0].open,
                                   end[1].text, end[1].shown, end[1].typed, (int)end[1].index, end[1].open);
                }
            }
        }
    }
    for (what = 0; what < 3; ++what) {      /* another popup, a menu, a dialog: none of them is closed */
        CbMeddler_ m;
        LnvNode other = {0u};
        LNV_REQUIRE(cb_meddle_open_(&m, &b, 0));
        if (what == 1) {
            LNV_CHECK_OK(lnv_ui_register_widget_menu(b.f.ui));
            LNV_CHECK_OK(lnv_ui_register_widget_menu_item(b.f.ui));
        }
        if (what == 2) LNV_CHECK_OK(lnv_ui_register_widget_dialog(b.f.ui));
        LNV_CHECK_OK(lnv_node_create(b.f.ui, what == 0 ? LNV_WIDGET_PANEL : what == 1 ? LNV_WIDGET_MENU : LNV_WIDGET_DIALOG, &other));
        if (what == 0) {
            LnvPopupDesc pd = lnv_popup_desc_default();
            pd.content = other;
            pd.anchor = b.cb;
            LNV_CHECK_OK(lnv_ui_open_popup(b.f.ui, &pd));
            m.popup = other;
            LNV_CHECK_OK(lnv_node_create(b.f.ui, LNV_WIDGET_SPIN_BOX, &m.spin));
        } else if (what == 1) {
            LnvNode item = {0u};
            LNV_CHECK_OK(lnv_node_create(b.f.ui, LNV_WIDGET_MENU_ITEM, &item));
            LNV_CHECK_OK(lnv_node_append(b.f.ui, other, item));
            LNV_CHECK_OK(lnv_menu_open_context(b.f.ui, other, b.cb, lnv_vec2(10.0f, 10.0f)));
            m.menu = other;
        } else {
            LNV_CHECK_OK(lnv_dialog_open(b.f.ui, other, b.cb));
            m.dialog = other;
        }
        cb_bound_step_(&b);
        LNV_CHECK(lnv_uipop_is_open_(b.f.ui, other));
        m.on = true;
        LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK(m.calls > 0 && m.allowed == 0);
        LNV_CHECK(lnv_uipop_is_open_(b.f.ui, other));
        m.on = false;
        if (what == 0) lnv_ui_close_popup(b.f.ui, other);
        else if (what == 1) lnv_menu_close(b.f.ui, other);
        else lnv_dialog_close(b.f.ui, other, 0);
        LNV_CHECK(!lnv_uipop_is_open_(b.f.ui, other));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    LNV_CHECK_EQ_INT(silent, 3);    /* `text`, or typing, when only a choice can be made and none is */
}

/* The model finds out in the formatter that it has fewer rows, and says so. The box looks at it in the next update, and what
 * the application or the user has just given it is not lost. */
static void test_pro_combo_box_fewer_rows_in_the_formatter(void)
{
    static CbBound_ b;
    uint32_t fewer;
    int what, at, late = 0;
    for (what = 0; what < 4; ++what) {      /* a text of the application, one of the user, an index, only a change */
        for (fewer = 0u; fewer < 4u; ++fewer) {
            for (at = 1; at <= 5; ++at) {
                CbMeddler_ m;
                CbEnd_ e;
                bool told;
                LNV_REQUIRE(cb_meddle_open_(&m, &b, what == 3 ? 0 : 2));
                LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 2));
                cb_bound_step_(&b);
                if (what == 1) cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, " of the user", 0u);
                m.fewer = fewer;
                m.fewer_at = at;
                if (what == 0) LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, "a text of its own"));
                else if (what == 1) cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
                else if (what == 2) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 3));
                else cb_meddle_tell_(&m, 4u, LNV_LIST_CHANGE_UPDATE);
                told = m.fewer_at == 0;
                if (told && what != 1) {
                    int64_t when;
                    LNV_CHECK(lnv_ui_needs_frame(b.f.ui, &when));
                }
                m.fewer_at = 0;
                cb_bound_step_(&b);
                cb_bound_step_(&b);
                LNV_CHECK_EQ_INT(m.past_end, 0);
                cb_end_get_(&b, &e);
                if (what == 0) LNV_CHECK(strcmp(e.text, "a text of its own") == 0);
                if (what == 1) LNV_CHECK(strstr(e.text, " of the user") != NULL);
                /* While there are no rows at all, selectedIndex stays as it is, for those to come (KI-2000). */
                if (what < 2) LNV_CHECK(e.index == -1 || (what == 0 && told && fewer == 0u));
                if (told) {
                    late++;
                    if (what >= 2) LNV_CHECK_EQ_INT(e.index, what == 3 && fewer == 3u ? 2 : (int32_t)fewer - 1);
                }
                if (what < 3) LNV_CHECK(strcmp(e.typed, e.text) == 0);
                LNV_CHECK(what == 3 || strcmp(e.shown, e.text) == 0);
                LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
                cb_bound_close_(&b);
            }
        }
    }
    LNV_CHECK(late > 20);
    for (what = 0; what < 2; ++what) {      /* and the application says at once which row it is to be then, or before the next update */
        CbMeddler_ m;
        LNV_REQUIRE(cb_meddle_open_(&m, &b, 0));
        cb_bound_set_(&b, "i", 3, NULL);
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        m.fewer = 2u;
        m.fewer_at = 1;
        m.sets_i = what == 0;
        cb_meddle_tell_(&m, 4u, LNV_LIST_CHANGE_UPDATE);
        LNV_CHECK_EQ_INT(m.fewer_at, 0);
        if (what == 1) cb_bound_set_(&b, "i", 0, NULL);
        cb_bound_step_(&b);
        cb_bound_step_(&b);
        cb_bound_is_(&b, __LINE__, "row 0", 0, 0, "");
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    {                                       /* the UI ends before that update: the model is left alone */
        CbMeddler_ m;
        LnvValue v;
        LNV_REQUIRE(cb_meddle_open_(&m, &b, 0));
        cb_bound_set_(&b, "i", 3, NULL);
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        m.fewer = 2u;
        m.fewer_at = 1;
        cb_meddle_tell_(&m, 4u, LNV_LIST_CHANGE_UPDATE);
        LNV_CHECK_EQ_INT(m.fewer_at, 0);
        lnv_ui_destroy(b.f.ui);
        b.f.ui = NULL;
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_store_get(b.store, "i", &v));
        LNV_CHECK_EQ_INT(v.u.i, 3);
        LNV_CHECK(m.on_change == NULL);
        lnv_store_destroy(b.store);
        pro_fx_destroy_(&b.f);
        LNV_CHECK(b.f.stats.live_allocs == 0);
    }
    for (what = 0; what < 4; ++what) {      /* the change waits for a box that has other items, or none, or is gone by then */
        CbMeddler_ m;
        LNV_REQUIRE(cb_meddle_open_(&m, &b, 0));
        m.fewer = 2u;
        m.fewer_at = 1;
        LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 3));
        LNV_CHECK_EQ_INT(m.fewer_at, 0);
        if (what == 0 || what == 2) LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        if (what == 1) LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, NULL, 0u));
        if (what >= 2) lnv_node_destroy(b.f.ui, b.cb);
        cb_bound_step_(&b);
        LNV_CHECK(m.on_change == NULL);
        cb_bound_close_(&b);
    }
    {                                       /* a model that never stops: the box looks once in each update */
        CbMeddler_ m;
        LNV_REQUIRE(cb_meddle_open_(&m, &b, 0));
        m.chatty = true;
        LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 3));
        cb_bound_step_(&b);
        cb_bound_step_(&b);
        m.chatty = false;
        cb_bound_step_(&b);
        LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), 3);
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
}

/* Return without memory: the text that the user has typed is confirmed, or it is still there. It is never lost. */
static void test_pro_combo_box_return_oom(void)
{
    static const char k_typed[] = "what the user has typed is longer than any buffer in a structure of ours, so it needs memory";
    static CbBound_ b;
    int64_t at;
    int kept = 0;
    bool done = false;
    for (at = 0; at < 60 && !done; ++at) {
        const char *t;
        LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, "red"));
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, k_typed, 0u);
        b.f.stats.fail_after = at;
        {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = LNV_KEY_RETURN;
            b.now += 1000000LL;
            fi.width = 800.0f;
            fi.height = 600.0f;
            fi.time_ns = b.now;
            (void)lnv_ui_push_event(b.f.ui, &ev);
            (void)lnv_ui_begin_frame(b.f.ui, &fi);
            (void)lnv_ui_update(b.f.ui);
        }
        done = b.f.stats.fail_after > 0;
        b.f.stats.fail_after = -1;
        t = lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL);
        LNV_CHECK(t[0] != '\0');
        cb_bound_step_(&b);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);     /* once more */
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
        t = lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL);
        kept += strstr(t, k_typed) != NULL ? 1 : 0;
        cb_bound_close_(&b);
    }
    LNV_CHECK(done);
    LNV_CHECK_EQ_INT(kept, (int)at);
}

/* How many handlers there are, and how many properties of its own the node has */
static uint32_t cb_count_of_(LnvUi *ui, LnvNode node)
{
    return lnv_handle_table_count(&ui->subs) * 1000u + lnv_ui_get_node_(ui, node)->own_prop_count;
}

static void cb_no_handler_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    LNV_UNUSED(user);
}

/* The box becomes editable while the user is typing: it takes over what it had, and leaves the field alone (KI-2046). Then the
 * user goes back, or on. Without memory it is not editable, and the user types on. */
static void test_pro_combo_box_editable_while_typing(void)
{
    static const char k_long[] = "a name that is longer than any of the buffers that the box has by now, which are of 64 bytes each";
    static const char *const k_items[] = {"red", k_long, "blue"};
    enum { ITEM, TEXT_OF_ITEM, OTHER_TEXT, NOTHING, KINDS };
    static CbBound_ b;
    int kind, go_on;
    for (kind = 0; kind < KINDS; ++kind) {
        const char *had = kind == NOTHING ? "" : kind == OTHER_TEXT ? "a text that is not in the list, and is too long for a buffer in "
                                                                      "the structure of the box" : k_long;
        const int32_t index = kind == ITEM || kind == TEXT_OF_ITEM ? 1 : -1;
        int refused = 0;
        for (go_on = 0; go_on < 2; ++go_on) {
            int64_t at;
            bool done = false;
            for (at = -1; at < 200 && !done; ++at) {
                LnvNode field;
                LnvResult r;
                LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
                LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
                /* Keep LNV_PROP_EDITABLE's own_props slot allocated so kind==NOTHING tests ComboBox taking over nothing. */
                LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false));
                LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
                if (kind == ITEM) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
                else if (kind != NOTHING) LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, had));
                LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
                cb_bound_step_(&b);
                field = lnv_node_first_child(b.f.ui, b.cb);
                LNV_CHECK_OK(lnv_node_set_string(b.f.ui, field, LNV_PROP_TEXT, ""));
                cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "e", 0u);
                LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL), "e") == 0);
                b.f.stats.fail_after = at;
                r = lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true);
                done = b.f.stats.fail_after > 0;
                b.f.stats.fail_after = -1;
                cb_bound_step_(&b);
                LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL), "e") == 0);
                LNV_CHECK_EQ_INT((int)lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE), (int)(r == LNV_OK));
                if (r != LNV_OK) {
                    refused++;
                    LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
                }
                cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
                LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL), "ex") == 0);
                LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), index);
                if (go_on != 0) {
                    cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
                    LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL), "ex") == 0);
                    LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), -1);
                } else {
                    cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
                    cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
                    LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL), had) == 0);
                    LNV_CHECK(cb_shows_(b.f.ui, b.cb, had));
                    LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), index);
                }
                cb_bound_close_(&b);
                if (lnv_test_current_failed()) {
                    printf("    kind %d, going on %d, allocation %d\n", kind, go_on, (int)at);
                    return;
                }
            }
            LNV_CHECK(done);
        }
        if ((refused > 0) != (kind != NOTHING)) { /* there is nothing to take over then */
            lnv_test_failf(__FILE__, __LINE__, "kind %d: %d times without memory", kind, refused);
        }
    }
}

/* `editable` or `filterable` without memory: refused, and the box is as it was, or there is a whole input field. */
static void test_pro_combo_box_editable_oom(void)
{
    static const char k_long[] = "a text of the application that is longer than any of the buffers that the box has by now, which are of 64 bytes";
    static const char *const k_items[] = {"red", k_long, "blue"};
    static const char k_row[] = "row 1, a name that is too long for a buffer in the structure";
    static const char k_other[] = "another row with a name that is longer than the one that this row had at first, so that a buffer "
                                  "for that one is too small 1, a name that is too long for a buffer in the structure";
    enum { TEXT, INDEX, TEXT_OF_ITEM, FILTER, FILTER_MODEL, EDIT_MODEL, FILTER_THEN_INDEX, FILTER_THEN_TEXT, FILTER_LATE, EDIT_UNKNOWN, KINDS };
    static CbBound_ b;
    int kind, once, pad;
    for (kind = 0; kind < KINDS; ++kind) {
        const bool model = kind == FILTER_MODEL || kind == EDIT_MODEL || kind == FILTER_LATE || kind == EDIT_UNKNOWN;
        const LnvPropId prop = kind == FILTER || kind == FILTER_MODEL || kind == FILTER_LATE ? LNV_PROP_FILTERABLE : LNV_PROP_EDITABLE;
        const bool text = kind == TEXT || kind == TEXT_OF_ITEM || kind == FILTER_THEN_TEXT;
        const bool items = !model && kind != TEXT && kind != FILTER_THEN_TEXT;
        const bool was_filterable = kind == FILTER_THEN_INDEX || kind == FILTER_THEN_TEXT;
        int refused = 0;
        for (pad = 0; pad < 8; ++pad) {     /* other handlers and properties, so that any of them can need more room */
            const int32_t tab = pad % 2 == 0 ? 3 : 0;
            uint32_t whole = 0u;
            for (once = 0; once < 2; ++once) {
                int64_t at;
                bool done = false;
                for (at = -1; at < 200 && !done; ++at) {
                    const char *want = kind == FILTER_LATE ? k_other : model ? k_row : k_long;
                    const char *const before = text || kind == FILTER_LATE || kind == EDIT_UNKNOWN ? "" : want;
                    const bool focused = at % 2 == 0;
                    const char *name = "row";
                    LnvListModelVtbl vt = k_cb_model_vtbl_;
                    CbGrowModel_ m;
                    LnvNode field;
                    LnvResult r;
                    int32_t index;
                    int i;
                    vt.count = cb_grow_count_;
                    vt.subscribe = cb_grow_subscribe_;
                    vt.unsubscribe = cb_grow_unsubscribe_;
                    memset(&m, 0, sizeof(m));
                    m.base.vtbl = &vt;
                    m.count = 3u;
                    LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
                    for (i = 0; i < 256 && b.f.ui->subs.slot_count_ % 256u != 256u - 1u - (uint32_t)pad; ++i) {
                        LNV_CHECK_OK(lnv_node_on(b.f.ui, b.f.root, LNV_UI_EVENT_CHANGE, 0u, cb_no_handler_, NULL, NULL));
                    }
                    LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_PLACEHOLDER, k_long));
                    if (tab != 0) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_TAB_INDEX, tab));
                    else LNV_CHECK_OK(lnv_node_set_length(b.f.ui, b.cb, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
                    if (pad >= 4) LNV_CHECK_OK(lnv_node_set_length(b.f.ui, b.cb, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
                    if (kind == EDIT_UNKNOWN) {     /* there was no memory for the row that is selected */
                        LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
                        name = NULL;
                        LNV_CHECK_EQ_INT(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name), LNV_ERR_OUT_OF_MEMORY);
                    } else if (model) LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name));
                    else if (items) LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
                    if (text) LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, k_long));
                    else if (kind != EDIT_UNKNOWN) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
                    if (was_filterable) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
                    if (kind == FILTER_LATE) {      /* the rows have changed, and there was no memory for the text */
                        name = NULL;
                        cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
                    }
                    if (focused) LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
                    cb_bound_step_(&b);
                    name = kind == FILTER_LATE ? "another row with a name that is longer than the one that this row had at first, so that "
                                                 "a buffer for that one is too small" : "row";
                    index = lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX);
                    b.f.stats.fail_once = once != 0;
                    b.f.stats.fail_after = at;
                    r = lnv_node_set_bool(b.f.ui, b.cb, prop, true);
                    done = b.f.stats.fail_after > 0;
                    b.f.stats.fail_after = -1;
                    if (r != LNV_OK) {
                        refused++;
                        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                        cb_bound_step_(&b);
                        field = lnv_node_first_child(b.f.ui, b.cb);
                        if (lnv_node_get_bool(b.f.ui, b.cb, prop) || (field.id != 0u) != was_filterable ||
                            lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_TAB_INDEX) != tab ||
                            (field.id != 0u && lnv_node_get_int(b.f.ui, field, LNV_PROP_TAB_INDEX) != tab) ||
                            lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX) != index ||
                            lnv_ui_focused(b.f.ui).id != (!focused ? 0u : field.id != 0u ? field.id : b.cb.id)) {
                            lnv_test_failf(__FILE__, __LINE__, "the box is not as it was");
                        }
                        if (!cb_shows_(b.f.ui, b.cb, before) ||
                            (field.id != 0u && strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL), before) != 0)) {
                            lnv_test_failf(__FILE__, __LINE__, "it does not show what it did");
                        }
                        if (items && !text) {        /* nothing of the text from then is left */
                            LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 2));
                            want = "blue";
                        }
                        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, prop, true));
                    }
                    cb_bound_step_(&b);
                    field = lnv_node_first_child(b.f.ui, b.cb);
                    if (field.id == 0u || strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL), want) != 0 ||
                        !cb_shows_(b.f.ui, b.cb, want) ||
                        strcmp(lnv_node_get_string(b.f.ui, field, LNV_PROP_PLACEHOLDER, NULL), k_long) != 0 ||
                        lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_TAB_INDEX) != tab ||
                        lnv_node_get_int(b.f.ui, field, LNV_PROP_TAB_INDEX) != tab ||
                        lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX) != (!items && !model ? -1 : want[0] == 'b' ? 2 : 1)) {
                        lnv_test_failf(__FILE__, __LINE__, "%d: the field has \"%.12s\"", (int)r,
                                       field.id != 0u ? lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL) : "no field");
                    }
                    if (field.id != 0u) {
                        const uint32_t has = cb_count_of_(b.f.ui, field);
                        if (whole == 0u) whole = has;
                        LNV_CHECK_EQ_INT((int)has, (int)whole);
                        LNV_CHECK(has >= 5000u);
                        if (!focused) LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
                        LNV_CHECK_EQ_U64(lnv_ui_focused(b.f.ui).id, field.id);
                        if (prop == LNV_PROP_EDITABLE) {
                            cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
                            cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
                            LNV_CHECK(strchr(lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL), 'x') != NULL);
                        }
                        if (items || model) {
                            LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
                            cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_DOWN);
                            LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), 2);
                        }
                    }
                    LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
                    cb_bound_close_(&b);
                    if (lnv_test_current_failed()) {
                        printf("    kind %d, pad %d, once %d, allocation %d\n", kind, pad, once, (int)at);
                        return;
                    }
                }
                LNV_CHECK(done);
            }
        }
        LNV_CHECK(refused > 7);
    }
}

/* Off without memory: the field is gone. The row that has no text now gets it when the rows change the next time. */
static void test_pro_combo_box_not_editable_oom(void)
{
    static CbBound_ b;
    int64_t at;
    bool done = false;
    for (at = 0; at < 60 && !done; ++at) {
        const char *name = "row";
        LnvListModelVtbl vt = k_cb_model_vtbl_;
        CbGrowModel_ m;
        vt.count = cb_grow_count_;
        vt.subscribe = cb_grow_subscribe_;
        vt.unsubscribe = cb_grow_unsubscribe_;
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 3u;
        LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, "pink"));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name));
        LNV_CHECK(cb_shows_(b.f.ui, b.cb, "pink"));
        LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), 1);
        b.f.stats.fail_after = at;
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false));
        done = b.f.stats.fail_after > 0;
        b.f.stats.fail_after = -1;
        cb_bound_step_(&b);
        LNV_CHECK(!lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE));
        LNV_CHECK_EQ_U64(lnv_node_first_child(b.f.ui, b.cb).id, 0u);
        cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
        LNV_CHECK(cb_shows_(b.f.ui, b.cb, "row 1, a name that is too long for a buffer in the structure"));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
    LNV_CHECK(done && at > 1);
}

static void cb_edit_again_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    CbBound_ *b = (CbBound_ *)user;
    LNV_UNUSED(ev);
    if (lnv_node_get_bool(ui, b->cb, LNV_PROP_FILTERABLE) || lnv_node_get_bool(ui, b->cb, LNV_PROP_EDITABLE)) return;
    LNV_CHECK_OK(lnv_node_set_bool(ui, b->cb, LNV_PROP_EDITABLE, true));
}

/* The box gets the focus of the field that goes, and a handler of that wants a field again: as if the application had set
 * `editable` first (`k` & 2). The user goes on typing (`k` & 1), and the model has nothing of it yet. */
static void test_pro_combo_box_editable_again_on_focus(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    static CbBound_ b;
    int k;
    for (k = 0; k < 4; ++k) {
        const char *shown;
        LnvNode field;
        LnvValue v;
        LNV_REQUIRE(cb_bound_open_(&b, 1, "green"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
        LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        cb_bound_step_(&b);
        LNV_CHECK_EQ_U64(lnv_ui_focused(b.f.ui).id, lnv_node_first_child(b.f.ui, b.cb).id);
        if ((k & 1) != 0) cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "bl", 0u);
        if ((k & 2) != 0) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        else LNV_CHECK_OK(lnv_node_on(b.f.ui, b.cb, LNV_UI_EVENT_FOCUS_GAINED, 0u, cb_edit_again_, &b, NULL));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, false));
        field = lnv_node_first_child(b.f.ui, b.cb);
        LNV_CHECK(lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE) && field.id != 0u);
        LNV_CHECK_EQ_U64(lnv_ui_focused(b.f.ui).id, field.id);
        cb_bound_step_(&b);
        shown = field.id != 0u ? lnv_node_get_string(b.f.ui, field, LNV_PROP_TEXT, NULL) : NULL;
        LNV_CHECK(shown != NULL && strcmp(shown, (k & 1) != 0 ? "blgreen" : "green") == 0);
        LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), 1);
        LNV_CHECK_OK(lnv_store_get(b.store, "t", &v));
        LNV_CHECK(v.u.str.len == 5u && memcmp(v.u.str.ptr, "green", 5u) == 0);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
        CB_IS("green", 1, 1, "green");
        cb_bound_close_(&b);
    }
}

/* An input field would be too deep in the tree. */
static void test_pro_combo_box_editable_too_deep(void)
{
    static CbBound_ b;
    LnvNode at;
    uint32_t i;
    LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
    at = b.f.root;
    lnv_node_detach(b.f.ui, b.cb);
    for (i = 0u; i < LNV_UI_MAX_DEPTH + 1u; ++i) {
        LnvNode n = {0u};
        LNV_CHECK_OK(lnv_node_create(b.f.ui, LNV_WIDGET_PANEL, &n));
        if (lnv_node_append(b.f.ui, at, n) != LNV_OK) {
            lnv_node_destroy(b.f.ui, n);
            break;
        }
        at = n;
    }
    LNV_REQUIRE(i > 0u && i <= LNV_UI_MAX_DEPTH);
    if (lnv_node_append(b.f.ui, at, b.cb) != LNV_OK) {
        LnvNode above = lnv_node_parent(b.f.ui, at);
        lnv_node_destroy(b.f.ui, at);
        LNV_REQUIRE(lnv_node_append(b.f.ui, above, b.cb) == LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(!lnv_node_get_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE));
    LNV_CHECK_EQ_U64(lnv_node_first_child(b.f.ui, b.cb).id, 0u);
    LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_TAB_INDEX), 0);
    LNV_CHECK_OK(lnv_node_append(b.f.ui, b.f.root, b.cb));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
    LNV_CHECK(lnv_node_first_child(b.f.ui, b.cb).id != 0u);
    cb_bound_close_(&b);
}

typedef struct CbTextModel_ {
    LnvModel base;
    CbBound_ *b;
    char got[96];
} CbTextModel_;

static LnvResult cb_text_get_(LnvModel *model, const char *path, LnvValue *out)
{
    LNV_UNUSED(model);
    LNV_UNUSED(path);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_STRING;
    out->u.str.ptr = "";
    return LNV_OK;
}

/* Gives the box other items and another selection, and only then looks at the text. */
static LnvResult cb_text_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    static const char *const k_other[] = {"one", "two"};
    CbTextModel_ *m = (CbTextModel_ *)model;
    CbBound_ *b = m->b;
    LNV_UNUSED(path);
    m->b = NULL;
    if (b != NULL) {
        LNV_CHECK_OK(lnv_combo_box_set_items(b->f.ui, b->cb, NULL, 0u));
        LNV_CHECK_OK(lnv_combo_box_set_items(b->f.ui, b->cb, k_other, 2u));
        LNV_CHECK_OK(lnv_node_set_int(b->f.ui, b->cb, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK(value->u.str.len < sizeof(m->got));
        if (value->u.str.len < sizeof(m->got)) memcpy(m->got, value->u.str.ptr, value->u.str.len); /* not snprintf: ASan does not see that read */
    }
    return LNV_OK;
}

static LnvResult cb_text_subscribe_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(path);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void cb_text_unsubscribe_(LnvModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

/* The text that a model is given stays good while the model does something to the box. */
static void test_pro_combo_box_changed_by_its_model(void)
{
    static const LnvModelVtbl k_vt = {(uint32_t)sizeof(LnvModelVtbl), cb_text_get_, cb_text_set_, cb_text_subscribe_, cb_text_unsubscribe_};
    static const char k_long[] = "an item whose text is too long for any buffer in a structure of ours, so it is on the heap";
    static const char *const k_items[] = {"red", k_long};
    static CbBound_ b;
    CbTextModel_ m;
    int k;
    for (k = 0; k < 3; ++k) {      /* the application sets the index; the user selects the item; the user types the text */
        LnvBindingDesc bd = lnv_binding_desc_default();
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &k_vt;
        LNV_REQUIRE(cb_bound_open_(&b, 0, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 2u));
        bd.model = &m.base;
        bd.path = "t";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(b.f.ui, b.cb, LNV_PROP_TEXT, &bd, NULL));
        if (k > 0) {
            LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 0));
            LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
        }
        cb_bound_step_(&b);
        if (k == 2) {
            LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, ""));
            cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, k_long, 0u);
        }
        m.b = &b;
        if (k == 0) (void)lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1);
        else cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, k == 1 ? LNV_KEY_DOWN : LNV_KEY_RETURN);
        LNV_CHECK(m.b == NULL);
        if (strcmp(m.got, k_long) != 0) lnv_test_failf(__FILE__, __LINE__, "%d: the model has read \"%.20s\"", k, m.got);
        cb_bound_step_(&b);
        cb_bound_close_(&b);
    }
}

/* No memory for a part of it: the box has the old value or the new one, and Escape keeps that one, whole. */
static void test_pro_combo_box_set_while_open_oom(void)
{
    static const char k_long[] = "a text of the application that is longer than any of the buffers that the box has by now, which are of 64 bytes";
    static const char *const k_items[] = {"red", k_long, "blue"};
    static CbBound_ b;
    int k;
    /* By its text; by its index; both also in a box that has never been open; the text while nothing has ever been selected;
     * the text while the user is typing. */
    for (k = 0; k < 22; ++k) {      /* from 4 on with 0 to 8 other properties, so that the node has no room for one more */
        static const LnvPropId k_other[] = {LNV_PROP_WIDTH, LNV_PROP_HEIGHT, LNV_PROP_MIN_WIDTH, LNV_PROP_MIN_HEIGHT,
                                            LNV_PROP_MAX_WIDTH, LNV_PROP_MAX_HEIGHT, LNV_PROP_ABSOLUTE_LEFT, LNV_PROP_ABSOLUTE_TOP};
        const bool typing = k >= 4 && k % 2 == 1;
        const char *const was = k >= 4 ? "" : "red";
        const int32_t was_index = k >= 4 ? -1 : 0;
        int other;
        int64_t at;
        int refused = 0;
        bool done = false;
        for (at = 0; at < 60 && !done; ++at) {
            LnvResult r;
            const char *want;
            LNV_REQUIRE(cb_bound_open_(&b, 0, "red"));
            LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
            LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
            for (other = 0; other < (k - 4) / 2; ++other) {
                LNV_CHECK_OK(lnv_node_set_length(b.f.ui, b.cb, k_other[other], lnv_length_dp(120.0f)));
            }
            if (k < 4) LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 0));
            LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
            cb_bound_step_(&b);
            if (k < 2) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_OPEN, true));
            cb_bound_step_(&b);
            if (typing) cb_bound_event_(&b, LNV_EVENT_TEXT_INPUT, "x", 0u);
            b.f.stats.fail_after = at;
            r = k % 2 == 0 || typing ? lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, k_long)
                       : lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1);
            done = b.f.stats.fail_after > 0;
            b.f.stats.fail_after = -1;
            LNV_CHECK(r == LNV_OK || (r == LNV_ERR_OUT_OF_MEMORY && !done));
            if (r != LNV_OK) refused++;
            cb_bound_step_(&b);
            want = r == LNV_OK ? k_long : was;
            LNV_CHECK_EQ_INT(lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX), r == LNV_OK ? 1 : was_index);
            LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL), want) == 0);
            if (!typing || r == LNV_OK) {
                const char *in_field = lnv_node_get_string(b.f.ui, lnv_node_first_child(b.f.ui, b.cb), LNV_PROP_TEXT, NULL);
                if (strcmp(in_field, want) != 0) {
                    lnv_test_failf(__FILE__, __LINE__, "%d, allocation %d (%d): the field has \"%.12s\"", k, (int)at, (int)r, in_field);
                }
            }
            if (typing && r != LNV_OK) {     /* what the user has typed is still there to be confirmed */
                cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_RETURN);
                want = lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL);
                LNV_CHECK(strchr(want, 'x') != NULL && strcmp(want, k_long) != 0);
                cb_bound_close_(&b);
                continue;
            }
            cb_bound_event_(&b, LNV_EVENT_KEY_DOWN, NULL, LNV_KEY_ESCAPE);
            if (strcmp(lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL), want) != 0 || !cb_shows_(b.f.ui, b.cb, want) ||
                lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX) != (r == LNV_OK ? 1 : was_index)) {
                lnv_test_failf(__FILE__, __LINE__, "%d, allocation %d (%d): \"%.12s\", %d", k, (int)at, (int)r,
                               lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL),
                               (int)lnv_node_get_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX));
            }
            cb_bound_close_(&b);
        }
        LNV_CHECK(done);
        LNV_CHECK(refused >= (k < 2 || k >= 4 ? 1 : 2));     /* less if the popup is open */
    }
}

static void cb_count_values_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    const CbBound_ *b = (const CbBound_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_VALUE_CHANGED && events[i].id.node.id == b->cb.id) ((CbBound_ *)user)->said++;
    }
}

/* New names of the selected item while the field cannot take them, and names that are the old ones */
static void test_pro_combo_box_names_change(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    static const char *const k_other[] = {"rot", "gruen", "blau"};
    static CbBound_ b;
    LnvListModelVtbl vt = k_cb_model_vtbl_;
    CbGrowModel_ m;
    LnvNode away = {0u};
    const char *name = "row";
    int64_t at;
    LNV_REQUIRE(cb_bound_open_(&b, 1, ""));
    LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
    cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(b.f.ui, cb_count_values_, &b));
    cb_bound_step_(&b);
    b.said = 0;
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    cb_bound_step_(&b);
    LNV_CHECK_EQ_INT(b.said, 0);
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_other, 3u));
    cb_bound_step_(&b);
    LNV_CHECK_EQ_INT(b.said, 1);
    CB_IS("gruen", 1, 1, "");
    /* While an input method is composing they stay out of the field, but not for longer. */
    LNV_CHECK_OK(lnv_node_focus(b.f.ui, b.cb, LNV_FOCUS_TAB));
    cb_bound_event_(&b, LNV_EVENT_TEXT_EDITING, "ni", 0u);
    LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
    LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, lnv_node_first_child(b.f.ui, b.cb), LNV_PROP_TEXT, NULL), "gruen") == 0);
    LNV_CHECK_OK(lnv_node_create(b.f.ui, LNV_WIDGET_BUTTON, &away));
    LNV_CHECK_OK(lnv_node_append(b.f.ui, b.f.root, away));
    LNV_CHECK_OK(lnv_node_focus(b.f.ui, away, LNV_FOCUS_TAB));
    cb_bound_step_(&b);
    CB_IS("green", 1, 1, "");
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(b.f.ui, NULL, NULL));
    cb_bound_close_(&b);
    /* No memory when the rows get new names: the next change makes up for it. */
    vt.count = cb_grow_count_;
    vt.subscribe = cb_grow_subscribe_;
    vt.unsubscribe = cb_grow_unsubscribe_;
    for (at = 0; at < 10; ++at) {
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        m.count = 3u;
        name = "row";
        LNV_REQUIRE(cb_bound_open_(&b, 1, ""));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_named_format_, &name));
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        cb_bound_step_(&b);
        name = "a line whose name is quite a bit longer than that of the row before it, so that no buffer has room for it";
        b.f.stats.fail_after = at;
        cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
        b.f.stats.fail_after = -1;
        cb_grow_to_(&m, 3u, LNV_LIST_CHANGE_RESET);
        {
            const char *field = lnv_node_get_string(b.f.ui, lnv_node_first_child(b.f.ui, b.cb), LNV_PROP_TEXT, NULL);
            LNV_CHECK(strncmp(field, name, strlen(name)) == 0);
            LNV_CHECK(cb_shows_(b.f.ui, b.cb, field));
        }
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, NULL, NULL, NULL));
        cb_bound_close_(&b);
    }
}

static void cb_destroy_box_(void *user, const char *path)
{
    CbBound_ *b = (CbBound_ *)user;
    LNV_UNUSED(path);
    lnv_node_destroy(b->f.ui, b->cb);
}

/* The row with the text of the box comes, its index goes to the model, and the model answers by destroying the box. */
static void test_pro_combo_box_destroyed_by_a_new_row(void)
{
    static CbBound_ b;
    LnvListModelVtbl vt = k_cb_model_vtbl_;
    LnvModel *model;
    uint64_t tok = 0u;
    int k;
    vt.count = cb_grow_count_;
    vt.subscribe = cb_grow_subscribe_;
    vt.unsubscribe = cb_grow_unsubscribe_;
    for (k = 0; k < 2; ++k) {
        CbGrowModel_ m;
        memset(&m, 0, sizeof(m));
        m.base.vtbl = &vt;
        LNV_REQUIRE(cb_bound_open_(&b, -1, "row 0"));
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
        cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
        LNV_CHECK_OK(lnv_combo_box_set_model(b.f.ui, b.cb, &m.base, cb_grow_format_, NULL));
        cb_bound_step_(&b);
        model = lnv_store_model(b.store);
        LNV_CHECK_OK(model->vtbl->subscribe(model, "i", cb_destroy_box_, &b, &tok));
        cb_grow_to_(&m, 1u, k == 0 ? LNV_LIST_CHANGE_INSERT : LNV_LIST_CHANGE_RESET);
        LNV_CHECK(!lnv_node_is_valid(b.f.ui, b.cb));
        LNV_CHECK(m.on_change == NULL); /* it has let go of the rows */
        cb_bound_step_(&b);
        model->vtbl->unsubscribe(model, tok);
        lnv_store_destroy(b.store);
        pro_fx_destroy_(&b.f);
        LNV_CHECK(b.f.stats.live_allocs == 0);
    }
}

typedef struct CbSwap_ {
    LnvUi *ui;
    LnvNode cb;
    int calls;
} CbSwap_;

static void cb_swap_items_(void *user, const char *path)
{
    static const char *const k_other[] = {"rot", "gruen", "blau"};
    CbSwap_ *sw = (CbSwap_ *)user;
    LNV_UNUSED(path);
    if (sw->calls++ == 0) LNV_CHECK_OK(lnv_combo_box_set_items(sw->ui, sw->cb, k_other, 3u));
}

/* The model behind selectedIndex answers a choice with other items, while the box is still busy with the text of the old one. */
static void test_pro_combo_box_items_replaced_by_a_choice(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        ProFx_ f;
        CbSwap_ sw;
        LnvStore *store = NULL;
        LnvModel *m;
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvValue v;
        LnvEvent kev;
        uint64_t tok = 0u;
        LnvNode cb = {0u};
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_store_create(f.ctx, NULL, &store) == LNV_OK);
        m = lnv_store_model(store);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_INT32;
        LNV_CHECK_OK(lnv_store_set(store, "i", &v));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        if (mode > 0) LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, mode == 1 ? LNV_PROP_FILTERABLE : LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 3u));
        bd.model = m;
        bd.path = "i";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, cb, LNV_PROP_SELECTED_INDEX, &bd, NULL));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 1000000LL);
        LNV_CHECK(cb_shows_(f.ui, cb, "red"));
        sw.ui = f.ui;
        sw.cb = cb;
        sw.calls = 0;
        LNV_CHECK_OK(m->vtbl->subscribe(m, "i", cb_swap_items_, &sw, &tok));
        LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_TAB));
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 2000000LL);
        memset(&kev, 0, sizeof(kev));
        kev.type = LNV_EVENT_KEY_DOWN;
        kev.u.key.key = LNV_KEY_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        kev.u.key.key = LNV_KEY_RETURN;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 3000000LL);
        LNV_CHECK(sw.calls > 0);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
        LNV_CHECK(cb_shows_(f.ui, cb, mode == 2 ? "green" : "gruen")); /* an editable box keeps the text that was chosen */
        if (mode > 0) {
            const char *shown = lnv_node_get_string(f.ui, lnv_node_first_child(f.ui, cb), LNV_PROP_TEXT, NULL);
            LNV_CHECK(strcmp(shown, mode == 2 ? "green" : "gruen") == 0);
        }
        m->vtbl->unsubscribe(m, tok);
        lnv_node_destroy(f.ui, cb);
        lnv_store_destroy(store);
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void test_pro_toast_queue_eviction_and_live(void)
{
    ProFx_ f;
    LnvNode toast = {0};
    LnvToastDesc d;
    uint64_t id1 = 0u, id2 = 0u, id3 = 0u;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, toast));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, toast, LNV_PROP_MAX_VISIBLE, 2));

    d = lnv_toast_desc_default();
    d.severity = LNV_TOAST_INFO;
    d.message_utf8 = "Info 1";
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id1));

    d.severity = LNV_TOAST_ERROR;
    d.message_utf8 = "Error 2";
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id2));

    /* Pushing 3rd toast with maxVisible=2 must evict non-error id1, keeping error id2. */
    d.severity = LNV_TOAST_SUCCESS;
    d.message_utf8 = "Success 3";
    d.live_region = LNV_LIVE_OFF;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id3));

    LNV_CHECK(lnv_toast_host_dismiss(f.ui, toast, id1) == LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_toast_host_dismiss(f.ui, toast, id2));
    LNV_CHECK(lnv_toast_host_dismiss(f.ui, toast, id2) == LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_toast_host_clear(f.ui, toast));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void spin_on_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*cnt)++;
}

static void test_pro_spin_box_double_precision_and_validation(void)
{
    ProFx_ f;
    LnvNode sb = {0};
    double val = 0.0;
    uint32_t changes = 0u;
    LnvEvent kev;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
    LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_CHANGE, 0u, spin_on_change_, &changes, NULL));

    /* Invalid range parameters must fail without mutating state. */
    LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb, 0.0, 10.0, 0.1, 1));
    LNV_CHECK(lnv_spin_box_set_range(f.ui, sb, 10.0, 5.0, 0.1, 1) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_spin_box_set_range(f.ui, sb, 0.0, 10.0, 0.0, 1) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_spin_box_set_range(f.ui, sb, 0.0, 10.0, 0.1, 16) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_spin_box_set_range(f.ui, sb, NAN, 10.0, 0.1, 1) == LNV_ERR_INVALID_ARGUMENT);

    /* Programmatic set_value / set_range must NOT dispatch onChange (matches Slider). */
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 5.0));
    LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
    LNV_CHECK(val == 5.0);
    LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb, 0.0, 3.0, 0.1, 1));
    LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
    LNV_CHECK(val == 3.0);
    LNV_CHECK(changes == 0u);

    /* User Up x3 from 0.0 with step=0.1, decimals=1 must yield exact 0.3 and fire onChange. */
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 0.0));
    pro_step_frame_(f.ui, 800.0f, 600.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_TAB));
    memset(&kev, 0, sizeof(kev));
    kev.type = LNV_EVENT_KEY_DOWN;
    kev.u.key.key = LNV_KEY_UP;
    for (int i = 0; i < 3; ++i) {
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 2000000LL + (int64_t)i * 1000000LL);
    }
    LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
    LNV_CHECK(fabs(val - 0.3) < 1e-12);
    LNV_CHECK(changes == 3u);

    /* A touchpad sends a notch in small parts: one step for the whole, not one for each. */
    {
        LnvEvent wev;
        LnvRect sb_box = lnv_node_window_bounds(f.ui, sb);
        memset(&wev, 0, sizeof(wev));
        wev.type = LNV_EVENT_POINTER_WHEEL;
        wev.u.pointer.x = sb_box.x + 4.0f;
        wev.u.pointer.y = sb_box.y + 4.0f;
        wev.u.pointer.wheel_y = 0.125f;
        wev.u.pointer.wheel_flags = LNV_WHEEL_PRECISE;
        for (int i = 0; i < 20; ++i) {
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &wev));
            pro_step_frame_(f.ui, 800.0f, 600.0f, 10000000LL + (int64_t)i * 1000000LL);
        }
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 0.5) < 1e-12);
        LNV_CHECK(changes == 5u);
        wev.u.pointer.wheel_y = -1.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &wev));
        pro_step_frame_(f.ui, 800.0f, 600.0f, 40000000LL);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 0.4) < 1e-12);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_string_overrides_validation_and_lookup(void)
{
    ProFx_ f;
    LnvUiStringEntry entries[3];
    LnvUiStringEntry dup[2];

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK(strcmp(lnv_ui_get_builtin_str_(f.ui, LNV_UI_STR_CUT), "Cut") == 0);

    /* Valid overrides + unknown future ID (ignored). */
    entries[0].id = LNV_UI_STR_CUT;
    entries[0].utf8 = "Ausschneiden";
    entries[1].id = LNV_UI_STR_SPIN_INCREMENT;
    entries[1].utf8 = "Erhoehen";
    entries[2].id = 999u;
    entries[2].utf8 = "Future";
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, entries, 3u));
    LNV_CHECK(strcmp(lnv_ui_get_builtin_str_(f.ui, LNV_UI_STR_CUT), "Ausschneiden") == 0);
    LNV_CHECK(strcmp(lnv_ui_get_builtin_str_(f.ui, LNV_UI_STR_SPIN_INCREMENT), "Erhoehen") == 0);
    LNV_CHECK(strcmp(lnv_ui_get_builtin_str_(f.ui, LNV_UI_STR_COPY), "Copy") == 0);

    /* Duplicate known ID must fail and preserve previous table. */
    dup[0].id = LNV_UI_STR_CUT;
    dup[0].utf8 = "X";
    dup[1].id = LNV_UI_STR_CUT;
    dup[1].utf8 = "Y";
    LNV_CHECK(lnv_ui_set_string_overrides(f.ui, dup, 2u) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strcmp(lnv_ui_get_builtin_str_(f.ui, LNV_UI_STR_CUT), "Ausschneiden") == 0);

    /* Clear overrides restores English defaults. */
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, NULL, 0u));
    LNV_CHECK(strcmp(lnv_ui_get_builtin_str_(f.ui, LNV_UI_STR_CUT), "Cut") == 0);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct RtTestHost_ {
    char clipboard[256];
    size_t clipboard_len;
    uint32_t clipboard_calls;
} RtTestHost_;

static LnvResult rt_test_set_clipboard_(void *user, const char *utf8)
{
    RtTestHost_ *h = (RtTestHost_ *)user;
    size_t n = utf8 != NULL ? strlen(utf8) : 0u;
    if (n >= sizeof(h->clipboard)) n = sizeof(h->clipboard) - 1u;
    if (n > 0u) memcpy(h->clipboard, utf8, n);
    h->clipboard[n] = '\0';
    h->clipboard_len = n;
    h->clipboard_calls++;
    return LNV_OK;
}

typedef struct RtLinkSpy_ {
    uint32_t calls;
    uint64_t last_link_id;
    bool destroy_node_on_call;
} RtLinkSpy_;

static void rt_test_on_link_(void *user, LnvUi *ui, LnvNode node, uint64_t link_id)
{
    RtLinkSpy_ *spy = (RtLinkSpy_ *)user;
    spy->calls++;
    spy->last_link_id = link_id;
    if (spy->destroy_node_on_call) {
        (void)lnv_node_destroy(ui, node);
    }
}

static LnvEvent rt_ptr_ev_(LnvEventType type, uint64_t pid, float x, float y, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = pid;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = (type == LNV_EVENT_POINTER_DOWN || type == LNV_EVENT_POINTER_UP) ? LNV_BUTTON_LEFT : LNV_BUTTON_NONE;
    ev.u.pointer.clicks = (type == LNV_EVENT_POINTER_DOWN || type == LNV_EVENT_POINTER_UP) ? 1u : 0u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    return ev;
}

static void rt_step_(LnvUi *ui, int64_t ts)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 640.0f;
    fi.height = 320.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = ts;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void test_pro_rich_text_spans_links_selection_and_a11y(void)
{
    ProFx_ f;
    RtTestHost_ host_data;
    LnvUiHostServices host;
    RtLinkSpy_ spy;
    LnvNode rt = {0};
    LnvRichTextSpan spans[5];
    LnvRichTextSpan bad_span;
    char buf[128];
    size_t out_len = 0u;
    LnvSemanticId rt_sid;
    LnvSemanticId kids[4];
    uint32_t n_kids = 0u;
    LnvSemanticInfo rt_info = lnv_semantic_info_init();
    LnvSemanticInfo link1_info = lnv_semantic_info_init();
    LnvSemanticInfo link2_info = lnv_semantic_info_init();
    LnvEvent ev;
    int64_t ts = 16 * LNV_NS_PER_MS;
    const char bad_utf8[2] = {(char)0xFFu, 'a'};
    const char *expected_plain = "Hello WorldDocs | API";
    size_t expected_len = strlen(expected_plain);

    memset(&host_data, 0, sizeof(host_data));
    memset(&host, 0, sizeof(host));
    memset(&spy, 0, sizeof(spy));
    host.size = (uint32_t)sizeof(host);
    host.user = &host_data;
    host.set_clipboard_text = rt_test_set_clipboard_;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, true));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, rt) == LNV_OK);
    LNV_CHECK_OK(lnv_rich_text_set_link_callback(f.ui, rt, rt_test_on_link_, &spy));

    /* Invalid UTF-8 span must fail atomically. */
    memset(&bad_span, 0, sizeof(bad_span));
    bad_span.text_utf8 = bad_utf8;
    bad_span.text_len = 2u;
    LNV_CHECK(lnv_rich_text_set_spans(f.ui, rt, &bad_span, 1u) == LNV_ERR_INVALID_DATA);

    /* Multi-style spans + NaN font_scale + 2 links. */
    memset(spans, 0, sizeof(spans));
    spans[0].text_utf8 = "Hello ";
    spans[0].text_len = 6u;
    spans[0].font_scale = (float)NAN;

    spans[1].text_utf8 = "World";
    spans[1].text_len = 5u;
    spans[1].style = LNV_RICH_TEXT_BOLD | LNV_RICH_TEXT_ITALIC | LNV_RICH_TEXT_STRIKETHROUGH | LNV_RICH_TEXT_CUSTOM_COLOR;
    spans[1].color = lnv_color8(220u, 80u, 40u, 255u);
    spans[1].font_scale = 1.25f;

    spans[2].text_utf8 = "Docs";
    spans[2].text_len = 4u;
    spans[2].style = LNV_RICH_TEXT_UNDERLINE;
    spans[2].link_id = 101u;

    spans[3].text_utf8 = " | ";
    spans[3].text_len = 3u;

    spans[4].text_utf8 = "API";
    spans[4].text_len = 3u;
    spans[4].style = LNV_RICH_TEXT_UNDERLINE | LNV_RICH_TEXT_CUSTOM_COLOR;
    spans[4].color = lnv_color8(30u, 140u, 240u, 255u);
    spans[4].link_id = 202u;

    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, spans, 5u));

    /* get_plain_text truncated copy contract (codepoint boundary, NUL-terminated). */
    LNV_CHECK(lnv_rich_text_get_plain_text(f.ui, rt, NULL, 0u, &out_len) == LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(out_len == 0u);
    LNV_CHECK(lnv_rich_text_get_plain_text(f.ui, rt, buf, 4u, &out_len) == LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(out_len == 3u);
    LNV_CHECK(strncmp(buf, expected_plain, 3u) == 0 && buf[3] == '\0');
    LNV_CHECK_OK(lnv_rich_text_get_plain_text(f.ui, rt, buf, sizeof(buf), &out_len));
    LNV_CHECK(out_len == expected_len);
    LNV_CHECK(strcmp(buf, expected_plain) == 0);

    rt_step_(f.ui, ts);
    ts += 16 * LNV_NS_PER_MS;

    /* Virtual children (LNV_ROLE_LINK, 1-based). */
    rt_sid = lnv_semantic_id_node(rt);
    n_kids = lnv_ui_semantic_children_ex(f.ui, rt_sid, kids, 4u);
    LNV_CHECK(n_kids == 2u);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, rt_sid, &rt_info));
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &link1_info));
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[1], &link2_info));
    LNV_CHECK(link1_info.base.role == LNV_ROLE_LINK);
    LNV_CHECK(link1_info.set_size == 2u && link1_info.pos_in_set == 1u);
    LNV_CHECK(link1_info.base.name != NULL && strcmp(link1_info.base.name, "Docs") == 0);
    LNV_CHECK(link2_info.base.role == LNV_ROLE_LINK);
    LNV_CHECK(link2_info.set_size == 2u && link2_info.pos_in_set == 2u);
    LNV_CHECK(link2_info.base.name != NULL && strcmp(link2_info.base.name, "API") == 0);

    /* Exact link hit-testing: clicking plain text must NOT trigger link_fn; clicking link 1 MUST trigger 101. */
    LNV_REQUIRE(link1_info.bounds_dip.w > 1.0f && link1_info.bounds_dip.h > 1.0f);
    {
        LnvVec2 l1_mid = lnv_vec2(link1_info.bounds_dip.x + link1_info.bounds_dip.w * 0.5f,
                                  link1_info.bounds_dip.y + link1_info.bounds_dip.h * 0.5f);
        LnvSemanticId hit = lnv_ui_semantic_hit_test(f.ui, l1_mid);
        LNV_CHECK(hit.node.id == kids[0].node.id && hit.sub_id == kids[0].sub_id);

        /* Plain text click near left edge of RichText. */
        ev = rt_ptr_ev_(LNV_EVENT_POINTER_DOWN, 1u, rt_info.bounds_dip.x + 2.0f,
                        rt_info.bounds_dip.y + rt_info.bounds_dip.h * 0.5f, ts);
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ts += 16 * LNV_NS_PER_MS;
        rt_step_(f.ui, ts);
        ev = rt_ptr_ev_(LNV_EVENT_POINTER_UP, 1u, rt_info.bounds_dip.x + 2.0f,
                        rt_info.bounds_dip.y + rt_info.bounds_dip.h * 0.5f, ts + LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ts += 16 * LNV_NS_PER_MS;
        rt_step_(f.ui, ts);
        LNV_CHECK(spy.calls == 0u);

        /* Click inside link 1. */
        ev = rt_ptr_ev_(LNV_EVENT_POINTER_DOWN, 1u, l1_mid.x, l1_mid.y, ts);
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ts += 16 * LNV_NS_PER_MS;
        rt_step_(f.ui, ts);
        ev = rt_ptr_ev_(LNV_EVENT_POINTER_UP, 1u, l1_mid.x, l1_mid.y, ts + LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ts += 16 * LNV_NS_PER_MS;
        rt_step_(f.ui, ts);
        LNV_CHECK(spy.calls == 1u && spy.last_link_id == 101u);
    }

    /* Semantic press on link 2 triggers 202. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, kids[1], LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK(spy.last_link_id == 202u);

    /* Selection + Primary+C copies plain text. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, rt, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts;
    ev.u.key.key = (LnvKey)'a';
    ev.u.key.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ts += 16 * LNV_NS_PER_MS;
    rt_step_(f.ui, ts);

    ev.timestamp_ns = ts;
    ev.u.key.key = (LnvKey)'c';
    ev.u.key.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ts += 16 * LNV_NS_PER_MS;
    rt_step_(f.ui, ts);
    LNV_CHECK(host_data.clipboard_calls == 1u);
    LNV_CHECK(strcmp(host_data.clipboard, expected_plain) == 0);

    /* selectable=false disables Primary+A/Primary+C. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, rt, LNV_PROP_SELECTABLE, false));
    host_data.clipboard[0] = '\0';
    ev.timestamp_ns = ts;
    ev.u.key.key = (LnvKey)'c';
    ev.u.key.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ts += 16 * LNV_NS_PER_MS;
    rt_step_(f.ui, ts);
    LNV_CHECK(host_data.clipboard_calls == 1u);

    /* Clear spans resets plain text and virtual children. */
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, NULL, 0u));
    LNV_CHECK_OK(lnv_rich_text_get_plain_text(f.ui, rt, buf, sizeof(buf), &out_len));
    LNV_CHECK(out_len == 0u && buf[0] == '\0');
    LNV_CHECK(lnv_ui_semantic_children_ex(f.ui, rt_sid, kids, 4u) == 0u);

    /* Reentry safety: destroying node inside link_fn must not crash. */
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, spans, 5u));
    rt_step_(f.ui, ts);
    n_kids = lnv_ui_semantic_children_ex(f.ui, rt_sid, kids, 4u);
    LNV_REQUIRE(n_kids == 2u);
    spy.destroy_node_on_call = true;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, kids[0], LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK(lnv_rich_text_get_plain_text(f.ui, rt, buf, sizeof(buf), &out_len) == LNV_ERR_STALE_HANDLE);

    /* 65536 distinct styled spans must deduplicate in O(n) and lay out without timeout/OOM. */
    {
        LnvNode rt_many = {0};
        LnvRichTextSpan *many = (LnvRichTextSpan *)calloc(LNV_RICH_TEXT_MAX_SPANS, sizeof(LnvRichTextSpan));
        uint32_t k;
        LNV_REQUIRE(many != NULL);
        for (k = 0u; k < LNV_RICH_TEXT_MAX_SPANS; ++k) {
            many[k].text_utf8 = "x";
            many[k].text_len = 1u;
            many[k].style = LNV_RICH_TEXT_CUSTOM_COLOR;
            many[k].color = lnv_color8((uint8_t)(k & 0xFFu), (uint8_t)((k >> 8) & 0xFFu), 200u, 255u);
            many[k].font_scale = 1.0f;
        }
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt_many) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, rt_many) == LNV_OK);
        LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt_many, many, LNV_RICH_TEXT_MAX_SPANS));
        rt_step_(f.ui, ts + 16 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_rich_text_get_plain_text(f.ui, rt_many, NULL, 0u, &out_len) == LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(out_len == 0u);
        free(many);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void rt_patch_synth_ttf_(uint8_t *ttf, size_t sz, uint16_t weight, bool italic, uint16_t adv_all)
{
    uint16_t ntbl = (uint16_t)(((uint16_t)ttf[4] << 8) | ttf[5]);
    uint16_t i;
    uint32_t head_off = 0u, head_len = 0u;
    uint32_t total_cs, adj;
    for (i = 0u; i < ntbl; ++i) {
        uint8_t *rec = ttf + 12u + (size_t)i * 16u;
        uint32_t off = ((uint32_t)rec[8] << 24) | ((uint32_t)rec[9] << 16) | ((uint32_t)rec[10] << 8) | rec[11];
        uint32_t len = ((uint32_t)rec[12] << 24) | ((uint32_t)rec[13] << 16) | ((uint32_t)rec[14] << 8) | rec[15];
        if (memcmp(rec, "OS/2", 4u) == 0 && len >= 64u) {
            uint16_t fsel = italic ? 0x0001u : (weight >= 700u ? 0x0020u : 0x0040u);
            ttf[off + 4u] = (uint8_t)(weight >> 8);
            ttf[off + 5u] = (uint8_t)(weight & 0xFFu);
            ttf[off + 62u] = (uint8_t)(fsel >> 8);
            ttf[off + 63u] = (uint8_t)(fsel & 0xFFu);
        } else if (memcmp(rec, "head", 4u) == 0 && len >= 54u) {
            uint16_t mac = (uint16_t)((weight >= 700u ? 1u : 0u) | (italic ? 2u : 0u));
            head_off = off;
            head_len = len;
            ttf[off + 8u] = ttf[off + 9u] = ttf[off + 10u] = ttf[off + 11u] = 0u;
            ttf[off + 44u] = (uint8_t)(mac >> 8);
            ttf[off + 45u] = (uint8_t)(mac & 0xFFu);
        } else if (memcmp(rec, "hmtx", 4u) == 0) {
            uint32_t k;
            for (k = 0u; k + 3u < len; k += 4u) {
                ttf[off + k] = (uint8_t)(adv_all >> 8);
                ttf[off + k + 1u] = (uint8_t)(adv_all & 0xFFu);
            }
        }
        {
            uint32_t cs = lnv_synth_checksum(ttf + off, len);
            rec[4] = (uint8_t)((cs >> 24) & 0xFFu);
            rec[5] = (uint8_t)((cs >> 16) & 0xFFu);
            rec[6] = (uint8_t)((cs >> 8) & 0xFFu);
            rec[7] = (uint8_t)(cs & 0xFFu);
        }
    }
    if (head_len >= 54u) {
        total_cs = lnv_synth_checksum(ttf, sz);
        adj = 0xB1B0AFBAu - total_cs;
        ttf[head_off + 8u] = (uint8_t)((adj >> 24) & 0xFFu);
        ttf[head_off + 9u] = (uint8_t)((adj >> 16) & 0xFFu);
        ttf[head_off + 10u] = (uint8_t)((adj >> 8) & 0xFFu);
        ttf[head_off + 11u] = (uint8_t)(adj & 0xFFu);
    }
}

/* KI-393: RichText inherits fontFamily, fontWeight, fontStyle, and lang from itself and ancestors. */
static void test_pro_rich_text_inherits_font_and_lang(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvFontSource srcs[5];
    LnvFontCollectionDesc fcd;
    uint8_t *ttfs[5] = {NULL};
    size_t sizes[5] = {0};
    LnvNode root, col, txt, rt;
    LnvRichTextSpan sp[2];
    int64_t ts = 16 * LNV_NS_PER_MS;
    float w_rt, w_tx;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttfs[0] = lnv_build_synth_multiscript_ttf("FamA", &sizes[0]);
    ttfs[1] = lnv_build_synth_multiscript_ttf("FamA", &sizes[1]);
    ttfs[2] = lnv_build_synth_multiscript_ttf("FamA", &sizes[2]);
    ttfs[3] = lnv_build_synth_multiscript_ttf("FamA", &sizes[3]);
    ttfs[4] = lnv_build_synth_multiscript_ttf("FamB", &sizes[4]);
    for (i = 0u; i < 5u; ++i) LNV_REQUIRE(ttfs[i] != NULL);
    rt_patch_synth_ttf_(ttfs[0], sizes[0], 400u, false, 500u); /* FamA Regular: 500 */
    rt_patch_synth_ttf_(ttfs[1], sizes[1], 600u, false, 700u); /* FamA SemiBold: 700 */
    rt_patch_synth_ttf_(ttfs[2], sizes[2], 700u, false, 850u); /* FamA Bold: 850 */
    rt_patch_synth_ttf_(ttfs[3], sizes[3], 400u, true,  620u); /* FamA Italic: 620 */
    rt_patch_synth_ttf_(ttfs[4], sizes[4], 400u, false, 960u); /* FamB Regular: 960 */

    memset(srcs, 0, sizeof(srcs));
    for (i = 0u; i < 5u; ++i) {
        srcs[i].data = ttfs[i];
        srcs[i].data_size = sizes[i];
    }
    fcd = lnv_font_collection_desc_default();
    fcd.sources = srcs;
    fcd.source_count = 5u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);

    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_FONT_SIZE, 20.0f));
    LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_FONT_FAMILY, "FamA"));
    LNV_REQUIRE(lnv_node_append(ui, root, col) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, txt, LNV_PROP_TEXT, "AAAA"));
    LNV_REQUIRE(lnv_node_append(ui, col, txt) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    memset(sp, 0, sizeof(sp));
    sp[0].text_utf8 = "AAAA";
    sp[0].text_len = 4u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt, sp, 1u));
    LNV_REQUIRE(lnv_node_append(ui, col, rt) == LNV_OK);

    /* 1. Default FamA Regular (500/1000 * 20 * 4 = 40 DIP). */
    rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
    w_tx = lnv_node_bounds(ui, txt).w;
    w_rt = lnv_node_bounds(ui, rt).w;
    LNV_CHECK_NEAR(w_tx, 40.0f, 0.5f);
    LNV_CHECK_NEAR(w_rt, w_tx, 0.5f);

    /* 2. Inherit fontFamily = "FamB" from parent -> 960/1000 * 20 * 4 = 76.8 DIP. */
    LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_FONT_FAMILY, "FamB"));
    rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
    w_tx = lnv_node_bounds(ui, txt).w;
    w_rt = lnv_node_bounds(ui, rt).w;
    LNV_CHECK_NEAR(w_tx, 76.8f, 0.5f);
    LNV_CHECK_NEAR(w_rt, w_tx, 0.5f);

    /* 3. Inherit fontWeight = 600 on FamA -> 700/1000 * 20 * 4 = 56 DIP. */
    LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_FONT_FAMILY, "FamA"));
    LNV_CHECK_OK(lnv_node_set_int(ui, col, LNV_PROP_FONT_WEIGHT, 600));
    rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
    w_tx = lnv_node_bounds(ui, txt).w;
    w_rt = lnv_node_bounds(ui, rt).w;
    LNV_CHECK_NEAR(w_tx, 56.0f, 0.5f);
    LNV_CHECK_NEAR(w_rt, w_tx, 0.5f);

    /* 4. BOLD span boosts weight to 700 (850/1000) while plain span keeps inherited 600 (700/1000). */
    sp[0].text_utf8 = "AA";
    sp[0].text_len = 2u;
    sp[0].style = 0u;
    sp[1].text_utf8 = "AA";
    sp[1].text_len = 2u;
    sp[1].style = LNV_RICH_TEXT_BOLD;
    LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt, sp, 2u));
    rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
    /* 2 * 14.0 + 2 * 17.0 = 62.0 DIP. */
    LNV_CHECK_NEAR(lnv_node_bounds(ui, rt).w, 62.0f, 0.5f);

    /* 5. Inherit fontStyle = ITALIC on RichText -> 620/1000 * 20 * 4 = 49.6 DIP. */
    sp[0].text_utf8 = "AAAA";
    sp[0].text_len = 4u;
    sp[0].style = 0u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt, sp, 1u));
    LNV_CHECK_OK(lnv_node_set_int(ui, col, LNV_PROP_FONT_WEIGHT, 400));
    LNV_CHECK_OK(lnv_node_set_enum(ui, rt, LNV_PROP_FONT_STYLE, LNV_FONT_STYLE_ITALIC));
    rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_NEAR(lnv_node_bounds(ui, rt).w, 49.6f, 0.5f);
    LNV_CHECK_OK(lnv_node_clear(ui, rt, LNV_PROP_FONT_STYLE));

    /* 6. Inherit lang: U+00BB is closing in "fr" (CL ÷ AL -> "AA »" | "BBBB") vs
     *    opening in "de" (OP × AL -> "AA " | "»BBBB"). */
    {
        const char *qtxt = "AA \xC2\xBB" "BBBB";
        uint32_t ls = 0u, le_fr = 0u, le_de = 0u;
        LnvSemanticId sid = lnv_semantic_id_node(rt);
        sp[0].text_utf8 = qtxt;
        sp[0].text_len = (uint32_t)strlen(qtxt);
        LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt, sp, 1u));
        LNV_CHECK_OK(lnv_node_set_length(ui, rt, LNV_PROP_WIDTH, lnv_length_dp(55.0f)));
        LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_LANG, "fr"));
        rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(ui, sid, 0u, 0u, &ls, &le_fr));
        LNV_CHECK_EQ_INT(le_fr, 5u); /* "AA »" */

        LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_LANG, "de"));
        rt_step_(ui, ts); ts += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(ui, sid, 0u, 0u, &ls, &le_de));
        LNV_CHECK_EQ_INT(le_de, 3u); /* "AA " */
    }

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    lnv_context_destroy(ctx);
    for (i = 0u; i < 5u; ++i) free(ttfs[i]);
}

/* RFC-0045 §5: RichText multi-click, Shift+Up/Down/Home/End/Ctrl+Right, cancel timing, and public text selection APIs. */
static void test_pro_rich_text_selection_rfc0045(void)
{
    ProFx_ f;
    RtTestHost_ host_data;
    LnvUiHostServices host;
    LnvNode col = {0}, rt = {0}, btn = {0}, pop = {0}, pop_btn = {0};
    LnvRichTextSpan sp[2];
    LnvTextRange rng;
    LnvRect b;
    LnvEvent ev;
    LnvPopupDesc pd;
    int64_t ts = 16 * LNV_NS_PER_MS;

    memset(&host_data, 0, sizeof(host_data));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &host_data;
    host.set_clipboard_text = rt_test_set_clipboard_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, true));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, col, rt) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, col, btn) == LNV_OK);

    memset(sp, 0, sizeof(sp));
    sp[0].text_utf8 = "hello world\n";
    sp[0].text_len = 12u;
    sp[1].text_utf8 = "second line";
    sp[1].text_len = 11u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, sp, 2u));
    rt_step_(f.ui, ts); ts += 16 * LNV_NS_PER_MS;

    /* Public APIs on RichText. */
    LNV_CHECK_OK(lnv_ui_text_set_selection(f.ui, rt, (LnvTextRange){0u, UINT32_MAX}));
    LNV_CHECK_OK(lnv_ui_text_get_selection(f.ui, rt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 23u);
    LNV_CHECK_OK(lnv_ui_text_copy_selection(f.ui, rt));
    LNV_CHECK(strcmp(host_data.clipboard, "hello world\nsecond line") == 0);

    /* Double-click selects word ("hello"); triple-click selects paragraph 0 ("hello world\n"). */
    b = lnv_node_window_bounds(f.ui, rt);
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = ts; ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u; ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 2u; ev.u.pointer.x = b.x + 8.0f; ev.u.pointer.y = b.y + 6.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.timestamp_ns = ts + 1000; ev.type = LNV_EVENT_POINTER_UP; ev.u.pointer.clicks = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts + 16 * LNV_NS_PER_MS); ts += 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_text_get_selection(f.ui, rt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);

    ev.timestamp_ns = ts; ev.type = LNV_EVENT_POINTER_DOWN; ev.u.pointer.clicks = 3u;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.timestamp_ns = ts + 1000; ev.type = LNV_EVENT_POINTER_UP; ev.u.pointer.clicks = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts + 16 * LNV_NS_PER_MS); ts += 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_text_get_selection(f.ui, rt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 12u);

    /* Identical plain text in set_spans keeps selection; modal popup keeps; same-window focus clears. */
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, sp, 2u));
    LNV_CHECK_OK(lnv_ui_text_get_selection(f.ui, rt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 12u);

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pop));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &pop_btn));
    LNV_CHECK_OK(lnv_node_append(f.ui, pop, pop_btn));
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd); pd.content = pop; pd.anchor = rt; pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    rt_step_(f.ui, ts); ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_text_get_selection(f.ui, rt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 12u);
    lnv_ui_close_popup(f.ui, pop);
    (void)lnv_node_destroy(f.ui, pop);

    LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_POINTER));
    rt_step_(f.ui, ts); ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_text_get_selection(f.ui, rt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 0u);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== T5-UI-06 Part 1: TreeView 100k + Cycle Guard & TableView 1M + TSan Async Sort ========= */

typedef struct TestTree100k_ {
    LnvTreeModel base;
    uint32_t top_count;
    uint32_t children_per_top;
    bool inject_cycle;
    bool inject_deep_chain;
    LnvTreeModelChangedFn sub_fn;
    void *sub_user;
} TestTree100k_;

static uint32_t tt100k_child_count_(const LnvTreeModel *m, uint64_t parent_id)
{
    const TestTree100k_ *t = (const TestTree100k_ *)m;
    if (t->inject_deep_chain) {
        if (parent_id < (uint64_t)(LNV_TREE_MAX_DEPTH + 16u)) return 1u;
        return 0u;
    }
    if (parent_id == LNV_TREE_ROOT_ID) return t->top_count;
    if (parent_id >= 1ull && parent_id <= (uint64_t)t->top_count) {
        return t->inject_cycle ? 1u : t->children_per_top;
    }
    return 0u;
}

static uint64_t tt100k_child_id_(const LnvTreeModel *m, uint64_t parent_id, uint32_t idx)
{
    const TestTree100k_ *t = (const TestTree100k_ *)m;
    if (t->inject_deep_chain) return parent_id + 1ull;
    if (parent_id == LNV_TREE_ROOT_ID) return (uint64_t)idx + 1ull;
    if (t->inject_cycle && parent_id == 1ull) return 1ull; /* self-cycle */
    return parent_id * 10000ull + (uint64_t)idx + 1ull;
}

static bool tt100k_has_children_(const LnvTreeModel *m, uint64_t node_id)
{
    return tt100k_child_count_(m, node_id) > 0u;
}

static LnvResult tt100k_create_item_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void tt100k_bind_item_(LnvUi *ui, LnvNode item_node, const LnvTreeModel *model,
                              uint64_t node_id, uint32_t depth, bool expanded, bool has_children,
                              void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item_node);
    LNV_UNUSED(model);
    LNV_UNUSED(node_id);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
}

static LnvResult tt100k_subscribe_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    TestTree100k_ *t = (TestTree100k_ *)m;
    t->sub_fn = fn;
    t->sub_user = user;
    if (out_token != NULL) *out_token = 1ull;
    return LNV_OK;
}

static void tt100k_unsubscribe_(LnvTreeModel *m, uint64_t token)
{
    TestTree100k_ *t = (TestTree100k_ *)m;
    LNV_UNUSED(token);
    t->sub_fn = NULL;
    t->sub_user = NULL;
}

static const LnvTreeModelVtbl tt100k_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl),
    tt100k_child_count_,
    tt100k_child_id_,
    tt100k_has_children_,
    NULL,
    tt100k_subscribe_,
    tt100k_unsubscribe_,
};

static LnvResult pro_set_scroll_(LnvUi *ui, LnvNode node, float x, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(x, y);
    return lnv_node_set(ui, node, LNV_PROP_SCROLL_OFFSET, &v);
}

static void test_pro_tree_view_100k_expand_collapse_and_cycle_guard(void)
{
    ProFx_ f;
    LnvNode tv;
    TestTree100k_ model;
    LnvTreeViewDelegate del;
    uint32_t vis_count = 0u;
    uint64_t nid = 0ull;
    uint32_t depth = 99u;
    int64_t allocs_after_warmup = 0;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(280.0f)));
    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 0.0f));

    memset(&model, 0, sizeof(model));
    model.base.vtbl = &tt100k_vtbl_;
    model.top_count = 100u;
    model.children_per_top = 999u; /* 100 + 100*999 = 100,000 nodes */

    del = lnv_tree_view_delegate_default();
    del.create_item = tt100k_create_item_;
    del.bind_item = tt100k_bind_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &model.base));

    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis_count));
    LNV_CHECK(vis_count == 100u);

    /* Incremental expand & collapse. */
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, 1ull));
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis_count));
    LNV_CHECK(vis_count == 1099u);
    LNV_CHECK_OK(lnv_tree_view_get_visible_node(f.ui, tv, 1u, &nid, &depth));
    LNV_CHECK(nid == 10001ull && depth == 1u);

    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, 2ull));
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis_count));
    LNV_CHECK(vis_count == 2098u);

    /* Warmup layout frame (at fractional scroll so max visible row count is pooled) & check zero-growth. */
    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 14.0f));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    allocs_after_warmup = f.stats.live_allocs;

    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 14000.0f));
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(f.stats.live_allocs == allocs_after_warmup);

    LNV_CHECK_OK(lnv_tree_view_collapse(f.ui, tv, 1ull));
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis_count));
    LNV_CHECK(vis_count == 1099u);
    LNV_CHECK_OK(lnv_tree_view_collapse(f.ui, tv, 2ull));
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis_count));
    LNV_CHECK(vis_count == 100u);

    /* Cycle guard. */
    model.inject_cycle = true;
    LNV_CHECK(lnv_tree_view_expand(f.ui, tv, 1ull) == LNV_ERR_INVALID_DATA);
    model.inject_cycle = false;

    /* Depth > LNV_TREE_MAX_DEPTH guard. */
    model.inject_deep_chain = true;
    LNV_CHECK(lnv_tree_view_set_model(f.ui, tv, &model.base) == LNV_OK);
    {
        uint64_t d;
        for (d = 1ull; d <= (uint64_t)(LNV_TREE_MAX_DEPTH + 4u); ++d) {
            LnvResult er = lnv_tree_view_expand(f.ui, tv, d);
            if (er == LNV_ERR_INVALID_DATA) break;
            LNV_CHECK_OK(er);
        }
        LNV_CHECK(d <= (uint64_t)(LNV_TREE_MAX_DEPTH + 4u));
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct TestTable1MModel_ {
    LnvListModel base;
    uint32_t count;
    uint32_t *order;
    uint32_t *values;
    LnvListModelChangedFn sub_fn;
    void *sub_user;
} TestTable1MModel_;

static uint32_t t1m_count_(const LnvListModel *m)
{
    return ((const TestTable1MModel_ *)m)->count;
}

static uint64_t t1m_item_key_(const LnvListModel *m, uint32_t idx)
{
    const TestTable1MModel_ *tm = (const TestTable1MModel_ *)m;
    if (tm->order != NULL && idx < tm->count) return (uint64_t)tm->order[idx] + 1ull;
    return (uint64_t)idx + 1ull;
}

static uint32_t t1m_index_of_key_(const LnvListModel *m, uint64_t key)
{
    const TestTable1MModel_ *tm = (const TestTable1MModel_ *)m;
    uint32_t i;
    if (key == 0ull || key > (uint64_t)tm->count) return LNV_LIST_NO_INDEX;
    if (tm->order == NULL) return (uint32_t)(key - 1ull);
    for (i = 0u; i < tm->count; ++i) {
        if ((uint64_t)tm->order[i] + 1ull == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult t1m_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    TestTable1MModel_ *tm = (TestTable1MModel_ *)m;
    tm->sub_fn = fn;
    tm->sub_user = user;
    if (out_token != NULL) *out_token = 1ull;
    return LNV_OK;
}

static void t1m_unsubscribe_(LnvListModel *m, uint64_t token)
{
    TestTable1MModel_ *tm = (TestTable1MModel_ *)m;
    LNV_UNUSED(token);
    tm->sub_fn = NULL;
    tm->sub_user = NULL;
}

static const LnvListModelVtbl t1m_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    t1m_count_,
    t1m_item_key_,
    NULL,
    t1m_index_of_key_,
    t1m_subscribe_,
    t1m_unsubscribe_,
};

static LnvResult t1m_create_cell_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out_node)
{
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void t1m_bind_cell_(LnvUi *ui, LnvNode cell_node, const LnvListModel *model,
                           uint32_t row_index, uint32_t col_id, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cell_node);
    LNV_UNUSED(model);
    LNV_UNUSED(row_index);
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
}

typedef struct TestSortAllocStats_ {
    LnvAtomicU64 live_allocs;
    LnvAtomicU64 total_allocs;
} TestSortAllocStats_;

static void *t1m_sort_alloc_(void *user, size_t size, size_t align)
{
    TestSortAllocStats_ *s = (TestSortAllocStats_ *)user;
    LNV_UNUSED(align);
    lnv_atomic_fetch_add_u64(&s->live_allocs, 1ull, LNV_ORDER_RELAXED);
    lnv_atomic_fetch_add_u64(&s->total_allocs, 1ull, LNV_ORDER_RELAXED);
    return malloc(size == 0u ? 1u : size);
}

static void *t1m_sort_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    LNV_UNUSED(old_size);
    LNV_UNUSED(align);
    return realloc(ptr, new_size == 0u ? 1u : new_size);
}

static void t1m_sort_free_(void *user, void *ptr, size_t size, size_t align)
{
    TestSortAllocStats_ *s = (TestSortAllocStats_ *)user;
    LNV_UNUSED(size);
    LNV_UNUSED(align);
    if (ptr != NULL) {
        lnv_atomic_fetch_sub_u64(&s->live_allocs, 1ull, LNV_ORDER_RELEASE);
        free(ptr);
    }
}

typedef struct TestSortShared_ {
    const uint32_t *values;
    LnvAtomicU64 ep1_expected;
    LnvAtomicU64 ep2_expected;
    LnvAtomicU64 active_epoch;
    LnvAtomicU32 done_epoch1;
    LnvAtomicU32 status_epoch1;
    LnvAtomicU32 done_epoch2;
    LnvAtomicU32 status_epoch2;
} TestSortShared_;

static int t1m_cmp_desc_(uint32_t a, uint32_t b, void *user)
{
    const TestSortShared_ *s = (const TestSortShared_ *)user;
    uint32_t va = s->values[a];
    uint32_t vb = s->values[b];
    if (va > vb) return -1;
    if (va < vb) return 1;
    return 0;
}

static void t1m_sort_done_(void *user, LnvResult status, uint64_t expected_epoch)
{
    TestSortShared_ *s = (TestSortShared_ *)user;
    if (expected_epoch == lnv_atomic_load_u64(&s->ep1_expected, LNV_ORDER_ACQUIRE)) {
        lnv_atomic_store_u32(&s->status_epoch1, (uint32_t)status, LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&s->done_epoch1, 1u, LNV_ORDER_RELEASE);
    } else if (expected_epoch == lnv_atomic_load_u64(&s->ep2_expected, LNV_ORDER_ACQUIRE)) {
        lnv_atomic_store_u32(&s->status_epoch2, (uint32_t)status, LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&s->done_epoch2, 1u, LNV_ORDER_RELEASE);
    }
}

static void test_pro_table_view_1m_rows_and_tsan_async_sort(void)
{
    ProFx_ f;
    LnvNode tv;
    LnvTableColumnDesc cols[3];
    LnvTableCellDelegate del;
    TestTable1MModel_ model_1m;
    int64_t allocs_after_warmup = 0;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 0.0f));

    cols[0] = lnv_table_column_desc_default();
    cols[0].column_id = 1u;
    cols[0].title_utf8 = "ID";
    cols[0].width_dip = 120.0f;
    cols[0].sortable = true;
    cols[1] = lnv_table_column_desc_default();
    cols[1].column_id = 2u;
    cols[1].title_utf8 = "Name";
    cols[1].width_dip = 200.0f;
    cols[1].sortable = true;
    cols[2] = lnv_table_column_desc_default();
    cols[2].column_id = 3u;
    cols[2].title_utf8 = "Score";
    cols[2].width_dip = 140.0f;
    cols[2].sortable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 3u));

    del = lnv_table_cell_delegate_default();
    del.create_cell = t1m_create_cell_;
    del.bind_cell = t1m_bind_cell_;
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tv, &del));

    /* Part A: 1,000,000 rows virtualization zero-growth check. */
    memset(&model_1m, 0, sizeof(model_1m));
    model_1m.base.vtbl = &t1m_vtbl_;
    model_1m.count = 1000000u;
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &model_1m.base));

    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 14.0f));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    allocs_after_warmup = f.stats.live_allocs;

    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 14000000.0f));
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(f.stats.live_allocs == allocs_after_warmup);

    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 27999000.0f));
    rt_step_(f.ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(f.stats.live_allocs == allocs_after_warmup);

    /* Part B: TSan concurrent background sort while main thread continuously drives UI frames. */
    {
        enum { N = 16384u };
        uint32_t *values = (uint32_t *)malloc(N * sizeof(uint32_t));
        uint32_t *idx1 = (uint32_t *)malloc(N * sizeof(uint32_t));
        uint32_t *scr1 = (uint32_t *)malloc(N * sizeof(uint32_t));
        uint32_t *idx2 = (uint32_t *)malloc(N * sizeof(uint32_t));
        uint32_t *scr2 = (uint32_t *)malloc(N * sizeof(uint32_t));
        LnvJobPool *pool = NULL;
        LnvJobPoolDesc pdesc = lnv_job_pool_desc_default();
        const LnvJobExecutor *ex = NULL;
        LnvJobGroup grp;
        TestSortShared_ shared;
        TestSortAllocStats_ sort_alloc_stats;
        LnvAllocator sort_alloc;
        uint64_t ep1 = 0ull, ep2 = 0ull;
        uint32_t i;
        bool committed = false;
        uint32_t sel_rows[4];
        uint32_t sel_total = 0u;

        LNV_REQUIRE(values != NULL && idx1 != NULL && scr1 != NULL && idx2 != NULL && scr2 != NULL);
        for (i = 0u; i < N; ++i) {
            values[i] = (i * 2654435761u) ^ 0xA5A5A5A5u;
            idx1[i] = i;
            idx2[i] = i;
        }
        model_1m.count = N;
        model_1m.order = NULL; /* Keep active model read-only while workers sort idx1/idx2 off-thread. */
        model_1m.values = values;
        LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &model_1m.base));
        LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 0.0f));
        /* Select row 42 (key = 43). */
        LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tv, 42u, true));

        memset(&shared, 0, sizeof(shared));
        shared.values = values;
        lnv_atomic_store_u64(&shared.active_epoch, 1ull, LNV_ORDER_RELEASE);
        memset(&sort_alloc_stats, 0, sizeof(sort_alloc_stats));
        sort_alloc = lnv_allocator_init();
        sort_alloc.user = &sort_alloc_stats;
        sort_alloc.alloc = t1m_sort_alloc_;
        sort_alloc.realloc = t1m_sort_realloc_;
        sort_alloc.free = t1m_sort_free_;

        pdesc.thread_count = 2u;
        LNV_REQUIRE(lnv_job_pool_create(&pdesc, &pool) == LNV_OK);
        ex = lnv_job_pool_executor(pool);
        LNV_CHECK_OK(lnv_job_group_init(&grp));

        LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tv, 3u, LNV_SORT_DESC, &ep1));
        LNV_CHECK(ep1 >= 1ull);
        lnv_atomic_store_u64(&shared.ep1_expected, ep1, LNV_ORDER_RELEASE);
        lnv_atomic_store_u64(&shared.ep2_expected, ep1 + 1ull, LNV_ORDER_RELEASE);
        lnv_atomic_store_u64(&shared.active_epoch, ep1, LNV_ORDER_RELEASE);
        LNV_CHECK_OK(lnv_table_sort_index_async(ex, &grp, &sort_alloc, idx1, scr1, N, t1m_cmp_desc_, &shared,
                                                &shared.active_epoch, ep1, t1m_sort_done_, &shared));

        /* Supersede epoch 1 with epoch 2 before/during execution. */
        LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tv, 3u, LNV_SORT_DESC, &ep2));
        LNV_CHECK(ep2 == ep1 + 1ull);
        lnv_atomic_store_u64(&shared.active_epoch, ep2, LNV_ORDER_RELEASE);
        LNV_CHECK_OK(lnv_table_sort_index_async(ex, &grp, &sort_alloc, idx2, scr2, N, t1m_cmp_desc_, &shared,
                                                &shared.active_epoch, ep2, t1m_sort_done_, &shared));

        /* Main thread drives UI frames concurrently while worker threads sort. */
        for (i = 0u; i < 12u; ++i) {
            rt_step_(f.ui, (int64_t)(64u + i * 16u) * LNV_NS_PER_MS);
        }

        lnv_job_group_wait(&grp, ex);
        lnv_job_group_destroy(&grp);
        lnv_job_pool_destroy(pool);

        LNV_CHECK(lnv_atomic_load_u64(&sort_alloc_stats.total_allocs, LNV_ORDER_ACQUIRE) == 2ull);
        LNV_CHECK(lnv_atomic_load_u64(&sort_alloc_stats.live_allocs, LNV_ORDER_ACQUIRE) == 0ull);

        LNV_CHECK(lnv_atomic_load_u32(&shared.done_epoch1, LNV_ORDER_ACQUIRE) == 1u);
        LNV_CHECK(lnv_atomic_load_u32(&shared.done_epoch2, LNV_ORDER_ACQUIRE) == 1u);
        LNV_CHECK(lnv_atomic_load_u32(&shared.status_epoch2, LNV_ORDER_ACQUIRE) == (uint32_t)LNV_OK);

        /* Stale epoch 1 must NOT commit. */
        LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep1, 3u, LNV_SORT_DESC, &committed));
        LNV_CHECK(!committed);

        /* Switch model order to completed sort array on UI thread before committing epoch 2. */
        model_1m.order = idx2;
        LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep2, 3u, LNV_SORT_DESC, &committed));
        LNV_CHECK(committed);

        for (i = 1u; i < N; ++i) {
            LNV_CHECK(values[idx2[i - 1u]] >= values[idx2[i]]);
        }
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 4u, &sel_total));
        LNV_CHECK(sel_total == 1u);
        LNV_CHECK(idx2[sel_rows[0]] == 42u);

        free(values);
        free(idx1);
        free(scr1);
        free(idx2);
        free(scr2);
    }

    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct TestPropSource_ {
    LnvPropertySource base;
    bool flag;
    float gain;
    uint32_t mode;
    uint32_t set_calls;
} TestPropSource_;

static uint32_t tps_count_(const LnvPropertySource *s)
{
    LNV_UNUSED(s);
    return 4u;
}

static LnvResult tps_describe_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out_e)
{
    static const char *const k_modes[3] = {"Low", "Medium", "High"};
    LNV_UNUSED(s);
    *out_e = lnv_property_entry_default();
    switch (idx) {
    case 0u:
        out_e->id = 10u;
        out_e->group_utf8 = "Audio";
        out_e->name_utf8 = "mute";
        out_e->display_name_utf8 = "Mute Audio";
        out_e->description_utf8 = "Mute output bus.";
        out_e->type = LNV_VALUE_BOOL;
        return LNV_OK;
    case 1u:
        out_e->id = 11u;
        out_e->group_utf8 = "Audio";
        out_e->name_utf8 = "gain";
        out_e->type = LNV_VALUE_FLOAT;
        out_e->min_value = 0.0f;
        out_e->max_value = 2.0f;
        out_e->step = 0.1f;
        return LNV_OK;
    case 2u:
        out_e->id = 12u;
        out_e->group_utf8 = "Quality";
        out_e->name_utf8 = "mode";
        out_e->type = LNV_VALUE_ENUM;
        out_e->enum_names = k_modes;
        out_e->enum_count = 3u;
        return LNV_OK;
    case 3u:
        out_e->id = 13u;
        out_e->group_utf8 = "Quality";
        out_e->name_utf8 = "version";
        out_e->type = LNV_VALUE_STRING;
        out_e->read_only = true;
        return LNV_OK;
    default:
        return LNV_ERR_NOT_FOUND;
    }
}

static LnvResult tps_get_(const LnvPropertySource *s, uint32_t prop_id, LnvValue *out_v)
{
    const TestPropSource_ *t = (const TestPropSource_ *)s;
    memset(out_v, 0, sizeof(*out_v));
    switch (prop_id) {
    case 10u:
        out_v->type = LNV_VALUE_BOOL;
        out_v->u.b = t->flag;
        return LNV_OK;
    case 11u:
        out_v->type = LNV_VALUE_FLOAT;
        out_v->u.f = t->gain;
        return LNV_OK;
    case 12u:
        out_v->type = LNV_VALUE_ENUM;
        out_v->u.bits = t->mode;
        return LNV_OK;
    case 13u:
        out_v->type = LNV_VALUE_STRING;
        out_v->u.str.ptr = "1.0";
        out_v->u.str.len = 3u;
        return LNV_OK;
    default:
        return LNV_ERR_NOT_FOUND;
    }
}

static LnvResult tps_set_(LnvPropertySource *s, uint32_t prop_id, const LnvValue *val)
{
    TestPropSource_ *t = (TestPropSource_ *)s;
    switch (prop_id) {
    case 10u:
        if (val->type != LNV_VALUE_BOOL) return LNV_ERR_INVALID_ARGUMENT;
        t->flag = val->u.b;
        t->set_calls++;
        return LNV_OK;
    case 11u:
        if (val->type != LNV_VALUE_FLOAT) return LNV_ERR_INVALID_ARGUMENT;
        t->gain = val->u.f;
        t->set_calls++;
        return LNV_OK;
    case 12u:
        if (val->type != LNV_VALUE_ENUM || val->u.bits >= 3u) return LNV_ERR_INVALID_ARGUMENT;
        t->mode = val->u.bits;
        t->set_calls++;
        return LNV_OK;
    case 13u:
        return LNV_ERR_UNSUPPORTED;
    default:
        return LNV_ERR_NOT_FOUND;
    }
}

static const LnvPropertySourceVtbl tps_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    tps_count_,
    tps_describe_,
    tps_get_,
    tps_set_,
};

static void test_pro_property_grid_reflection_filter_and_edit(void)
{
    ProFx_ f;
    LnvNode pg, btn;
    TestPropSource_ src;
    LnvPropertySource *node_src = NULL;
    uint32_t vis = 0u;
    LnvPropertyEntry ent;
    bool is_grp = false;
    LnvValue v;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(380.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

    memset(&src, 0, sizeof(src));
    src.base.vtbl = &tps_vtbl_;
    src.gain = 0.75f;
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &src.base));

    /* 2 group headers ("Audio", "Quality") + 4 properties = 6 visible rows. */
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK(vis == 6u);
    LNV_CHECK_OK(lnv_property_grid_get_visible_entry(f.ui, pg, 0u, &ent, &is_grp));
    LNV_CHECK(is_grp);
    LNV_CHECK_OK(lnv_property_grid_get_visible_entry(f.ui, pg, 1u, &ent, &is_grp));
    LNV_CHECK(!is_grp && ent.id == 10u);

    /* Collapse "Audio" group -> 1 header + 1 header + 2 Quality properties = 4 rows. */
    LNV_CHECK_OK(lnv_property_grid_toggle_group(f.ui, pg, "Audio"));
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK(vis == 4u);
    LNV_CHECK_OK(lnv_property_grid_toggle_group(f.ui, pg, "Audio"));
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK(vis == 6u);

    /* Case-insensitive filterText ("mute" -> "Audio" header + "Mute Audio" = 2 rows). */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_FILTER_TEXT, "MUTE"));
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK_EQ_U64(vis, 2u);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_FILTER_TEXT, ""));
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK(vis == 6u);

    /* Edit & read-only guard. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BOOL;
    v.u.b = true;
    LNV_CHECK_OK(lnv_property_grid_set_value(f.ui, pg, 10u, &v));
    LNV_CHECK(src.flag && src.set_calls == 1u);
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "2.0";
    v.u.str.len = 3u;
    LNV_CHECK(lnv_property_grid_set_value(f.ui, pg, 13u, &v) == LNV_ERR_UNSUPPORTED);

    /* Built-in UI node reflection adapter. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, btn) == LNV_OK);
    LNV_CHECK_OK(lnv_property_source_from_ui_node(f.ui, btn, &node_src));
    LNV_REQUIRE(node_src != NULL);
    LNV_CHECK(node_src->vtbl->count(node_src) > 0u);
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, node_src));
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK(vis > 2u);
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    lnv_property_source_destroy(node_src);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct TvReenterCtx_ {
    LnvUi *ui;
    LnvNode tv;
    TestTree100k_ *active_model;
    TestTree100k_ *heap_model;
    LnvTreeModel *replacement_model;
    int mode; /* 1=clear+free heap model, 2=replace model, 3=destroy tree, 4=same-model reset + sync rebuild */
    uint32_t calls;
} TvReenterCtx_;

static void tv_reenter_on_sel_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TvReenterCtx_ *rc = (TvReenterCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    rc->calls++;
    if (rc->mode == 1) {
        (void)lnv_tree_view_set_model(rc->ui, rc->tv, NULL);
        if (rc->heap_model != NULL) {
            free(rc->heap_model);
            rc->heap_model = NULL;
        }
    } else if (rc->mode == 2) {
        (void)lnv_tree_view_set_model(rc->ui, rc->tv, rc->replacement_model);
    } else if (rc->mode == 3) {
        lnv_node_destroy(rc->ui, rc->tv);
    } else if (rc->mode == 4 && rc->active_model != NULL) {
        LnvTreeChange chg;
        uint32_t vis_sync = 0u;
        memset(&chg, 0, sizeof(chg));
        chg.kind = LNV_TREE_CHANGE_RESET;
        chg.parent_id = LNV_TREE_ROOT_ID;
        /* Mutate the same model instance so node id=1 is now a different row, notify,
         * and force a synchronous rebuild (clearing tree_dirty) inside the callback. */
        rc->active_model->top_count = 5u;
        rc->active_model->children_per_top = 3u;
        if (rc->active_model->sub_fn != NULL) {
            rc->active_model->sub_fn(rc->active_model->sub_user, &chg);
        }
        (void)lnv_tree_view_visible_count(rc->ui, rc->tv, &vis_sync);
    }
}

static void pro_push_click_(LnvUi *ui, float x, float y, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = t_ns;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = t_ns + LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    rt_step_(ui, t_ns + 2 * LNV_NS_PER_MS);
}

/* ==== T5-UI-07 Step 1: DockSpace Layout Tree, Lifecycle, Reentrancy, Keyboard & Semantics ==== */

static void ds_push_key_(LnvUi *ui, LnvKey key, uint32_t mods, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = t_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    ev.timestamp_ns = t_ns + LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    rt_step_(ui, t_ns + 2 * LNV_NS_PER_MS);
}

static void ds_push_click_(LnvUi *ui, float x, float y, int64_t t_ns)
{
    pro_push_click_(ui, x, y, t_ns);
}

static void test_pro_dock_space_lifecycle_splits_and_atomic_failure(void)
{
    ProFx_ f;
    LnvNode dock, c1, c2, c3, c4, c_bad, c_oom, detached_parent;
    LnvDockPanelDesc d;
    uint32_t cnt = 99u;
    char buf[160];
    size_t out_len = 0u;
    LnvRect b1, b2;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

    /* DockSpace has content="none": direct lnv_node_append must be rejected. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c_bad) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_node_append(f.ui, dock, c_bad), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_bad).id, 0u);

    /* Empty DockSpace queries. */
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_INT(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), &out_len), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(out_len, 0u);

    /* Validation & atomic failure: failed add_panel MUST NOT take ownership of desc.content! */
    {
        char id_a[16] = "editor";
        char id_b[16] = "editor"; /* distinct pointer address, identical UTF-8 bytes */
        char long_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 4u];
        memset(long_id, 'a', LNV_DOCK_MAX_PANEL_ID_BYTES + 2u);
        long_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 2u] = '\0';

        /* Self-anchor by UTF-8 bytes (distinct pointers) -> INVALID_ARGUMENT. */
        d = lnv_dock_panel_desc_default();
        d.panel_id = id_a;
        d.title_utf8 = "Editor";
        d.content = c_bad;
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, id_b, LNV_DOCK_DROP_LEFT, 0.5f),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_bad).id, 0u);

        /* Non-NULL unknown anchor on empty tree -> NOT_FOUND. */
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, "missing", LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_bad).id, 0u);

        /* Invalid zone / NaN / Inf split_ratio -> INVALID_ARGUMENT (even on empty tree). */
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, 99u, 0.5f), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_LEFT, (float)NAN),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_LEFT, (float)INFINITY),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_LEFT, -(float)INFINITY),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_bad).id, 0u);

        /* Invalid panel_id: empty / control char / over 128 bytes / invalid UTF-8. */
        d.panel_id = "";
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_INVALID_ARGUMENT);
        d.panel_id = "bad\nid";
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_INVALID_DATA);
        d.panel_id = "\xFF\xFE";
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_INVALID_DATA);
        d.panel_id = long_id;
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_bad).id, 0u);

        /* Already-attached content subtree must be rejected without stealing it. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &detached_parent) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, detached_parent, c_bad) == LNV_OK);
        d.panel_id = "editor";
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_bad).id, detached_parent.id);
        lnv_node_destroy(f.ui, detached_parent);
    }

    /* Empty tree + NULL anchor creates first default center group & deep-copies strings. */
    {
        char stack_id[32] = "main_editor";
        char stack_title[32] = "Main Editor";
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c1) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = stack_id;
        d.title_utf8 = stack_title;
        d.content = c1;
        d.min_width_dip = 150.0f;
        d.min_height_dip = 90.0f;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        /* Clobber caller stack buffers immediately to verify deep copy. */
        memset(stack_id, 'X', sizeof(stack_id) - 1u);
        memset(stack_title, 'Y', sizeof(stack_title) - 1u);

        LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
        LNV_CHECK_EQ_U64(cnt, 1u);

        /* Short buffer -> truncated NUL-terminated copy + LIMIT_EXCEEDED with actual copied bytes. */
        LNV_CHECK_EQ_INT(lnv_dock_space_active_panel(f.ui, dock, buf, 4u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(out_len, 3u);
        LNV_CHECK(strcmp(buf, "mai") == 0);
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), &out_len));
        LNV_CHECK_EQ_U64(out_len, 11u);
        LNV_CHECK(strcmp(buf, "main_editor") == 0);
    }

    /* Duplicate panel_id rejected without taking ownership of content. */
    {
        LnvNode c_dup;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c_dup) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "main_editor";
        d.content = c_dup;
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_dup).id, 0u);
        lnv_node_destroy(f.ui, c_dup);
    }

    /* Split RIGHT with extreme finite split_ratio (clamped to [0.05, 0.95] & min_width enforced). */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c2) == LNV_OK);
    d = lnv_dock_panel_desc_default();
    d.panel_id = "inspector";
    d.title_utf8 = "Inspector";
    d.content = c2;
    d.min_width_dip = 180.0f;
    d.min_height_dip = 80.0f;
    /* Ratio 0.001 clamps to 0.05, then min_width_dip=180 lifts inspector to >= 180 dip. */
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "main_editor", LNV_DOCK_DROP_RIGHT, 0.001f));

    /* Add tabbed sibling into default center group (NULL anchor) & vertical split BOTTOM. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c3) == LNV_OK);
    d = lnv_dock_panel_desc_default();
    d.panel_id = "outline";
    d.title_utf8 = "Outline";
    d.content = c3;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c4) == LNV_OK);
    d = lnv_dock_panel_desc_default();
    d.panel_id = "console";
    d.title_utf8 = "Console";
    d.content = c4;
    d.min_height_dip = 90.0f;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "main_editor", LNV_DOCK_DROP_BOTTOM, 0.30f));

    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    b1 = lnv_node_window_bounds(f.ui, c3); /* active tab in center group */
    b2 = lnv_node_window_bounds(f.ui, c2); /* inspector on right */
    LNV_CHECK(b2.w >= 179.5f);
    LNV_CHECK(b1.w >= 149.5f);
    LNV_CHECK(lnv_node_window_bounds(f.ui, c4).h >= 89.5f);

    /* dock_panel self-anchor (distinct pointers) & unknown anchor fail atomically. */
    {
        char a1[16] = "console";
        char a2[16] = "console";
        LNV_CHECK_EQ_INT(lnv_dock_space_dock_panel(f.ui, dock, a1, a2, LNV_DOCK_DROP_LEFT, 0.5f),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_dock_space_dock_panel(f.ui, dock, "console", "no_such", LNV_DOCK_DROP_LEFT, 0.5f),
                         LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_dock_space_dock_panel(f.ui, dock, "console", "inspector", LNV_DOCK_DROP_LEFT, (float)NAN),
                         LNV_ERR_INVALID_ARGUMENT);
    }

    /* OOM sweep on add_panel: must return OOM without taking ownership of c_oom. */
    {
        int attempt;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c_oom) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "oom_panel";
        d.title_utf8 = "OOM";
        d.content = c_oom;
        for (attempt = 0; attempt < 6; ++attempt) {
            LnvResult ar;
            f.stats.fail_after = attempt;
            ar = lnv_dock_space_add_panel(f.ui, dock, &d, "inspector", LNV_DOCK_DROP_TOP, 0.4f);
            f.stats.fail_after = -1;
            if (ar == LNV_OK) {
                LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "oom_panel"));
                break;
            }
            LNV_CHECK_EQ_INT(ar, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, c_oom).id, 0u);
            LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
            LNV_CHECK_EQ_U64(cnt, 4u);
        }
        if (lnv_ui_get_node_(f.ui, c_oom) != NULL && lnv_node_parent(f.ui, c_oom).id == 0u) {
            lnv_node_destroy(f.ui, c_oom);
        }
    }

    /* OOM sweep on dock_panel: preserves prior active panel & panel count atomically. */
    {
        int attempt;
        char before_act[160], after_act[160];
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, before_act, sizeof(before_act), NULL));
        for (attempt = 0; attempt < 4; ++attempt) {
            LnvResult dr;
            f.stats.fail_after = attempt;
            dr = lnv_dock_space_dock_panel(f.ui, dock, "outline", "inspector", LNV_DOCK_DROP_BOTTOM, 0.5f);
            f.stats.fail_after = -1;
            if (dr == LNV_OK) break;
            LNV_CHECK_EQ_INT(dr, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
            LNV_CHECK_EQ_U64(cnt, 4u);
            LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, after_act, sizeof(after_act), NULL));
            LNV_CHECK(strcmp(before_act, after_act) == 0);
        }
    }

    /* Depth limit (LNV_DOCK_MAX_DEPTH = 32): 33rd nested split rejects with LIMIT_EXCEEDED without taking content. */
    {
        LnvNode deep_dock, deep_c, extra_c;
        char prev_id[32] = "d0";
        uint32_t k;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &deep_dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, deep_dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &deep_c) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = prev_id;
        d.content = deep_c;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, deep_dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        for (k = 1u; k < LNV_DOCK_MAX_DEPTH; ++k) {
            char cur_id[32];
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &deep_c) == LNV_OK);
            snprintf(cur_id, sizeof(cur_id), "d%u", k);
            d = lnv_dock_panel_desc_default();
            d.panel_id = cur_id;
            d.content = deep_c;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, deep_dock, &d, prev_id, LNV_DOCK_DROP_RIGHT, 0.5f));
            memcpy(prev_id, cur_id, sizeof(prev_id));
        }
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &extra_c) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "too_deep";
        d.content = extra_c;
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, deep_dock, &d, prev_id, LNV_DOCK_DROP_RIGHT, 0.5f),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, extra_c).id, 0u);
        lnv_node_destroy(f.ui, extra_c);
        lnv_node_destroy(f.ui, deep_dock);
    }

    /* Re-dock console into inspector's tab group (collapses console's old split), then remove all. */
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "console", "inspector", LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "console") == 0);
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "console"));
    /* Owned content c4 must have been destroyed. */
    LNV_CHECK(lnv_ui_get_node_(f.ui, c4) == NULL);
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "inspector"));
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "outline"));
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "main_editor"));
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_INT(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), &out_len), LNV_ERR_NOT_FOUND);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct DsReenterCtx_ {
    LnvUi *ui;
    LnvNode dock;
    int action; /* 0=observe only, 1=remove panel, 2=destroy dock, 3=dock_panel */
    uint32_t h1_calls;
    uint32_t h2_calls;
    char h1_seen[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    char h2_seen[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
} DsReenterCtx_;

static void ds_reenter_h1_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsReenterCtx_ *ctx = (DsReenterCtx_ *)user;
    const LnvDockEventArgs *args = (const LnvDockEventArgs *)ev->args;
    LNV_UNUSED(ui);
    ctx->h1_calls++;
    if (args != NULL && args->panel_id != NULL) {
        size_t len = strlen(args->panel_id);
        if (len > LNV_DOCK_MAX_PANEL_ID_BYTES) len = LNV_DOCK_MAX_PANEL_ID_BYTES;
        memcpy(ctx->h1_seen, args->panel_id, len);
        ctx->h1_seen[len] = '\0';
        if (ctx->action == 1) {
            (void)lnv_dock_space_remove_panel(ctx->ui, ctx->dock, args->panel_id);
        } else if (ctx->action == 2) {
            lnv_node_destroy(ctx->ui, ctx->dock);
        } else if (ctx->action == 3) {
            (void)lnv_dock_space_dock_panel(ctx->ui, ctx->dock, args->panel_id, NULL, LNV_DOCK_DROP_LEFT, 0.4f);
        }
    }
}

static void ds_reenter_h2_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsReenterCtx_ *ctx = (DsReenterCtx_ *)user;
    const LnvDockEventArgs *args = (const LnvDockEventArgs *)ev->args;
    LNV_UNUSED(ui);
    ctx->h2_calls++;
    if (args != NULL && args->panel_id != NULL) {
        size_t len = strlen(args->panel_id);
        if (len > LNV_DOCK_MAX_PANEL_ID_BYTES) len = LNV_DOCK_MAX_PANEL_ID_BYTES;
        memcpy(ctx->h2_seen, args->panel_id, len);
        ctx->h2_seen[len] = '\0';
    }
}

static void test_pro_dock_space_close_request_reentrancy_and_bubbling_id(void)
{
    ProFx_ f;
    LnvNode dock, c1, c2;
    LnvDockPanelDesc d;
    DsReenterCtx_ rc;
    uint32_t cnt = 0u;
    LnvRect wb;

    /* Part A: Close button / Ctrl+W only dispatches onPanelClose; allowClose/closable=false suppresses it. */
    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c1) == LNV_OK);
    d = lnv_dock_panel_desc_default();
    d.panel_id = "doc_a";
    d.title_utf8 = "Doc A";
    d.content = c1;
    d.closable = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c2) == LNV_OK);
    d = lnv_dock_panel_desc_default();
    d.panel_id = "pinned_b";
    d.title_utf8 = "Pinned B";
    d.content = c2;
    d.closable = false;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "doc_a", LNV_DOCK_DROP_CENTER, 0.5f));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);

    memset(&rc, 0, sizeof(rc));
    rc.ui = f.ui;
    rc.dock = dock;
    rc.action = 0;
    LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_PANEL_CLOSE, 0u, ds_reenter_h1_, &rc, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, f.root, LNV_UI_EVENT_PANEL_CLOSE, 0u, ds_reenter_h2_, &rc, NULL));

    /* pinned_b (closable=false) is active: Ctrl+W must NOT emit onPanelClose. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, (LnvKey)'w', LNV_MOD_CTRL, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(rc.h1_calls, 0u);

    /* Activate doc_a, disable allowClose on DockSpace: Ctrl+W suppressed. */
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "doc_a"));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, dock, LNV_PROP_ALLOW_CLOSE, false));
    rt_step_(f.ui, 40 * LNV_NS_PER_MS);
    ds_push_key_(f.ui, (LnvKey)'w', LNV_MOD_CTRL, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(rc.h1_calls, 0u);

    /* Re-enable allowClose: clicking doc_a close button dispatches onPanelClose WITHOUT removing panel. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, dock, LNV_PROP_ALLOW_CLOSE, true));
    rt_step_(f.ui, 56 * LNV_NS_PER_MS);
    wb = lnv_node_window_bounds(f.ui, dock);
    /* 2 tabs across 400dp -> each tab is 200dp wide; doc_a is [0, 200), close icon near x = 200 - 5 - 7 = 188. */
    ds_push_click_(f.ui, wb.x + 188.0f, wb.y + 14.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(rc.h1_calls, 1u);
    LNV_CHECK_EQ_U64(rc.h2_calls, 1u);
    LNV_CHECK(strcmp(rc.h1_seen, "doc_a") == 0);
    LNV_CHECK(strcmp(rc.h2_seen, "doc_a") == 0);
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 2u); /* still present until app explicitly removes it */

    /* Part B: Reentrant remove_panel in H1; bubbling H2 must STILL safely read original args->panel_id! */
    rc.action = 1;
    rc.h1_seen[0] = '\0';
    rc.h2_seen[0] = '\0';
    ds_push_key_(f.ui, (LnvKey)'w', LNV_MOD_CTRL, 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(rc.h1_calls, 2u);
    LNV_CHECK_EQ_U64(rc.h2_calls, 2u);
    LNV_CHECK(strcmp(rc.h1_seen, "doc_a") == 0);
    LNV_CHECK(strcmp(rc.h2_seen, "doc_a") == 0);
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 1u);

    /* Part C: Reentrant destroy of DockSpace itself inside H1; bubbling H2 still reads panel_id safely! */
    {
        LnvNode c3;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c3) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "doom_tab";
        d.content = c3;
        d.closable = true;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "pinned_b", LNV_DOCK_DROP_RIGHT, 0.5f));
        rt_step_(f.ui, 96 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
        rc.action = 2;
        rc.h1_seen[0] = '\0';
        rc.h2_seen[0] = '\0';
        ds_push_key_(f.ui, (LnvKey)'w', LNV_MOD_CTRL, 112 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(rc.h1_calls, 3u);
        LNV_CHECK_EQ_U64(rc.h2_calls, 3u);
        LNV_CHECK(strcmp(rc.h1_seen, "doom_tab") == 0);
        LNV_CHECK(strcmp(rc.h2_seen, "doom_tab") == 0);
        LNV_CHECK_EQ_INT(lnv_dock_space_panel_count(f.ui, dock, &cnt), LNV_ERR_STALE_HANDLE);
    }

    /* Part D: Reentrant dock_panel inside onActivePanelChange must be safe. */
    {
        LnvNode dock2, p1, p2;
        DsReenterCtx_ ac;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock2) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock2) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "p1";
        d.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock2, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "p2";
        d.content = p2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock2, &d, "p1", LNV_DOCK_DROP_CENTER, 0.5f));

        memset(&ac, 0, sizeof(ac));
        ac.ui = f.ui;
        ac.dock = dock2;
        ac.action = 3;
        LNV_CHECK_OK(lnv_node_on(f.ui, dock2, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u, ds_reenter_h1_, &ac, NULL));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock2, "p1"));
        LNV_CHECK(ac.h1_calls >= 1u);
        rt_step_(f.ui, 128 * LNV_NS_PER_MS);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_dock_space_keyboard_equivalents_and_semantics(void)
{
    ProFx_ f;
    LnvNode dock, c1, c2, c3, inner_btn;
    LnvDockPanelDesc d;
    char buf[160];
    uint32_t layout_events = 0u;
    LnvSemanticId dock_sid, kids[32];
    uint32_t kid_cnt = 0u, i;
    LnvSemanticInfo info;
    bool saw_tab_list = false, saw_tab = false, saw_splitter = false;
    LnvSemanticId splitter_sid = {0u}, tab_c_sid = {0u};

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &inner_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, c1, inner_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c3) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "alpha";
    d.title_utf8 = "Alpha";
    d.content = c1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    d.panel_id = "beta";
    d.title_utf8 = "Beta";
    d.content = c2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "alpha", LNV_DOCK_DROP_CENTER, 0.5f));

    d.panel_id = "gamma";
    d.title_utf8 = "Gamma";
    d.content = c3;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "alpha", LNV_DOCK_DROP_RIGHT, 0.4f));

    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "alpha"));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);

    /* Focus inside descendant button: LINEAR Ctrl+Tab cycles forward (alpha -> beta -> gamma -> alpha),
     * Ctrl+Shift+Tab cycles backward (alpha -> gamma -> beta -> alpha), and Super+Tab is ignored! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, dock, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR));
    LNV_CHECK_OK(lnv_node_focus(f.ui, inner_btn, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_SUPER, 24 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "alpha") == 0);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "beta") == 0);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL, 40 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "gamma") == 0);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL, 48 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "alpha") == 0);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT, 56 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "gamma") == 0);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT, 64 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "beta") == 0);

    /* Semantics: DockSpace root + virtual TAB_LIST / TAB / SPLITTER children + actions. */
    dock_sid = lnv_semantic_id_node(dock);
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, dock_sid, &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_DOCK_SPACE);

    kid_cnt = lnv_ui_semantic_children_ex(f.ui, dock_sid, kids, 32u);
    LNV_CHECK(kid_cnt >= 6u); /* 1 splitter + 2 tab_lists + 3 tabs (+ active content nodes) */
    for (i = 0u; i < kid_cnt && i < 32u; ++i) {
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        if (lnv_ui_semantic_info(f.ui, kids[i], &info) != LNV_OK) continue;
        if (info.base.role == LNV_ROLE_TAB_LIST) saw_tab_list = true;
        if (info.base.role == LNV_ROLE_TAB) {
            saw_tab = true;
            if (info.base.name != NULL && strcmp(info.base.name, "Gamma") == 0) {
                tab_c_sid = kids[i];
            }
        }
        if (info.base.role == LNV_ROLE_SPLITTER) {
            saw_splitter = true;
            splitter_sid = kids[i];
        }
    }
    LNV_CHECK(saw_tab_list && saw_tab && saw_splitter);
    LNV_REQUIRE(tab_c_sid.node.id != 0u && splitter_sid.node.id != 0u);

    /* Semantic TAB select activates Gamma; semantic SPLITTER increment updates split_ratio. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, tab_c_sid, LNV_SEM_ACTION_SELECT, NULL));
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "gamma") == 0);

    {
        float ratio_before = 0.0f, ratio_after = 0.0f;
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, splitter_sid, &info));
        ratio_before = info.base.value;

        LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, splitter_sid, LNV_SEM_ACTION_INCREMENT, NULL));
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, splitter_sid, &info));
        ratio_after = info.base.value;
        LNV_CHECK(ratio_after > ratio_before + 0.04f);
    }

    /* Keyboard dock equivalent (Ctrl+Shift+Down) & arrow splitter nudge fire onLayoutChange. */
    {
        DsReenterCtx_ lc;
        memset(&lc, 0, sizeof(lc));
        lc.ui = f.ui;
        lc.dock = dock;
        LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, ds_reenter_h1_, &lc, NULL));
        LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
        ds_push_key_(f.ui, LNV_KEY_LEFT, 0u, 80 * LNV_NS_PER_MS);
        ds_push_key_(f.ui, LNV_KEY_DOWN, LNV_MOD_CTRL | LNV_MOD_SHIFT, 96 * LNV_NS_PER_MS);
        layout_events = lc.h1_calls;
        LNV_CHECK(layout_events >= 2u);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== PR #307 Review Failing-First Regressions (Items 1-5) =================================== */

typedef struct DsFocusReenterCtx_ {
    LnvUi *ui;
    LnvNode dock;
    int mode; /* 1=remove B + recreate B, 2=destroy dock, 3=reentrant activate A */
    uint32_t focus_lost_calls;
    uint32_t active_events;
    char last_active_ev[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
} DsFocusReenterCtx_;

static void ds_focus_reenter_on_lost_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsFocusReenterCtx_ *fc = (DsFocusReenterCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    fc->focus_lost_calls++;
    if (fc->mode == 1) {
        LnvNode replacement;
        LnvDockPanelDesc d = lnv_dock_panel_desc_default();
        (void)lnv_dock_space_remove_panel(fc->ui, fc->dock, "b");
        if (lnv_node_create(fc->ui, LNV_WIDGET_PANEL, &replacement) == LNV_OK) {
            d.panel_id = "b";
            d.title_utf8 = "Recreated B";
            d.content = replacement;
            (void)lnv_dock_space_add_panel(fc->ui, fc->dock, &d, "a", LNV_DOCK_DROP_CENTER, 0.5f);
        }
        /* Reset active event counter AFTER callback's own mutations so we catch any stale
         * event emitted by the outer interrupted activate_panel("b") call. */
        fc->active_events = 0u;
        fc->last_active_ev[0] = '\0';
    } else if (fc->mode == 2) {
        lnv_node_destroy(fc->ui, fc->dock);
    } else if (fc->mode == 3) {
        (void)lnv_dock_space_activate_panel(fc->ui, fc->dock, "a");
        fc->active_events = 0u;
        fc->last_active_ev[0] = '\0';
    }
}

static void ds_focus_reenter_on_active_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsFocusReenterCtx_ *fc = (DsFocusReenterCtx_ *)user;
    const LnvDockEventArgs *args = (const LnvDockEventArgs *)ev->args;
    LNV_UNUSED(ui);
    fc->active_events++;
    if (args != NULL && args->panel_id != NULL) {
        size_t len = strlen(args->panel_id);
        if (len > LNV_DOCK_MAX_PANEL_ID_BYTES) len = LNV_DOCK_MAX_PANEL_ID_BYTES;
        memcpy(fc->last_active_ev, args->panel_id, len);
        fc->last_active_ev[len] = '\0';
    }
}

static void test_pro_dock_space_focus_loss_reentrancy_non_event_stack(void)
{
    int mode;
    for (mode = 1; mode <= 3; ++mode) {
        ProFx_ f;
        LnvNode dock, pa, pb, btn_a;
        LnvDockPanelDesc d;
        DsFocusReenterCtx_ fc;

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn_a) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, pa, btn_a) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);

        d = lnv_dock_panel_desc_default();
        d.panel_id = "a";
        d.content = pa;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "b";
        d.content = pb;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "a", LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "a"));
        rt_step_(f.ui, 16 * LNV_NS_PER_MS);

        LNV_CHECK_OK(lnv_node_focus(f.ui, btn_a, LNV_FOCUS_PROGRAM));
        memset(&fc, 0, sizeof(fc));
        fc.ui = f.ui;
        fc.dock = dock;
        fc.mode = mode;
        LNV_CHECK_OK(lnv_node_on(f.ui, btn_a, LNV_UI_EVENT_FOCUS_LOST, 0u, ds_focus_reenter_on_lost_, &fc, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u, ds_focus_reenter_on_active_, &fc, NULL));

        if (mode == 1 || mode == 2) {
            /* Direct non-event-stack public API call (callback_depth == 0)! */
            LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "b"));
        } else {
            LnvNode pc;
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pc) == LNV_OK);
            d = lnv_dock_panel_desc_default();
            d.panel_id = "c";
            d.content = pc;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "a", LNV_DOCK_DROP_CENTER, 0.5f));
        }

        LNV_CHECK_EQ_U64(fc.focus_lost_calls, 1u);
        if (mode == 1) {
            /* Outer interrupted activate_panel("b") MUST NOT emit a stale event for recreated "b"! */
            LNV_CHECK_EQ_U64(fc.active_events, 0u);
        } else if (mode == 2) {
            uint32_t cnt = 0u;
            LNV_CHECK_EQ_INT(lnv_dock_space_panel_count(f.ui, dock, &cnt), LNV_ERR_STALE_HANDLE);
        } else {
            char cur[64];
            LNV_CHECK_EQ_U64(fc.active_events, 0u);
            LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, cur, sizeof(cur), NULL));
            LNV_CHECK(strcmp(cur, "a") == 0);
        }

        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

typedef struct DsMutProbeState_ {
    LnvNode dock;
    LnvNode spare_content;
    uint32_t measure_hits;
    uint32_t arrange_hits;
    uint32_t draw_hits;
    bool all_writes_rejected;
    bool reads_ok;
} DsMutProbeState_;

static void ds_mut_probe_run_(LnvUi *ui, DsMutProbeState_ *ps)
{
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    uint32_t cnt = 0u;
    char buf[64];
    d.panel_id = "illegal";
    d.content = ps->spare_content;
    if (lnv_dock_space_add_panel(ui, ps->dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f) != LNV_ERR_PRECONDITION) {
        ps->all_writes_rejected = false;
    }
    if (lnv_dock_space_remove_panel(ui, ps->dock, "p1") != LNV_ERR_PRECONDITION) {
        ps->all_writes_rejected = false;
    }
    if (lnv_dock_space_activate_panel(ui, ps->dock, "p2") != LNV_ERR_PRECONDITION) {
        ps->all_writes_rejected = false;
    }
    if (lnv_dock_space_dock_panel(ui, ps->dock, "p1", "p2", LNV_DOCK_DROP_RIGHT, 0.5f) != LNV_ERR_PRECONDITION) {
        ps->all_writes_rejected = false;
    }
    {
        const char *min_js = "{\"version\":1,\"root\":null,\"floating\":[]}";
        LnvStrBuf sb;
        if (lnv_dock_space_load_layout(ui, ps->dock, min_js, strlen(min_js)) != LNV_ERR_PRECONDITION) {
            ps->all_writes_rejected = false;
        }
        lnv_strbuf_init(&sb, ui->alloc);
        if (lnv_dock_space_save_layout(ui, ps->dock, &sb) != LNV_OK || sb.len == 0u) {
            ps->reads_ok = false;
        }
        lnv_strbuf_destroy(&sb);
    }
    if (lnv_dock_space_panel_count(ui, ps->dock, &cnt) != LNV_OK || cnt != 2u ||
        lnv_dock_space_active_panel(ui, ps->dock, buf, sizeof(buf), NULL) != LNV_OK) {
        ps->reads_ok = false;
    }
}

static LnvMeasureResult ds_mut_probe_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    DsMutProbeState_ *ps = (DsMutProbeState_ *)self->state;
    LnvMeasureResult mr;
    LNV_UNUSED(c);
    if (ps != NULL && ps->dock.id != 0u) {
        ps->measure_hits++;
        ds_mut_probe_run_(self->ui, ps);
    }
    mr.size = lnv_vec2(40.0f, 40.0f);
    mr.baseline = NAN;
    return mr;
}

static void ds_mut_probe_arrange_(const LnvWidgetSelf *self, LnvRect bounds)
{
    DsMutProbeState_ *ps = (DsMutProbeState_ *)self->state;
    LNV_UNUSED(bounds);
    if (ps != NULL && ps->dock.id != 0u) {
        ps->arrange_hits++;
        ds_mut_probe_run_(self->ui, ps);
    }
}

static void ds_mut_probe_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    DsMutProbeState_ *ps = (DsMutProbeState_ *)self->state;
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
    if (ps != NULL && ps->dock.id != 0u) {
        ps->draw_hits++;
        ds_mut_probe_run_(self->ui, ps);
    }
}

static void test_pro_dock_space_layout_draw_mutability_guard(void)
{
    ProFx_ f;
    static const LnvWidgetCallbacks probe_cb = {
        (uint32_t)sizeof(LnvWidgetCallbacks),
        NULL,
        NULL,
        ds_mut_probe_measure_,
        ds_mut_probe_arrange_,
        ds_mut_probe_draw_,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
    LnvWidgetClassId probe_cls = 0u;
    LnvWidgetClassDesc cd;
    LnvNode dock, probe_n, p2, spare;
    LnvDockPanelDesc d;
    DsMutProbeState_ *ps;
    uint32_t cnt = 0u;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "DsMutProbe";
    cd.base = "Control";
    cd.content = LNV_CONTENT_NONE;
    cd.callbacks = &probe_cb;
    cd.state_size = sizeof(DsMutProbeState_);
    cd.state_align = LNV_ALIGNOF(DsMutProbeState_);
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &probe_cls));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

    LNV_REQUIRE(lnv_node_create(f.ui, probe_cls, &probe_n) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &spare) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "p1";
    d.content = probe_n;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d.panel_id = "p2";
    d.content = p2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "p1", LNV_DOCK_DROP_RIGHT, 0.5f));

    ps = (DsMutProbeState_ *)lnv_ui_get_node_(f.ui, probe_n)->widget_state;
    ps->dock = dock;
    ps->spare_content = spare;
    ps->all_writes_rejected = true;
    ps->reads_ok = true;

    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    /* Exercise draw phase mutability guard as well via in_draw flag (headless UI fixture has no canvas). */
    {
        LnvWidgetSelf draw_self;
        draw_self.ui = f.ui;
        draw_self.node = probe_n;
        draw_self.state = ps;
        f.ui->in_draw = true;
        ds_mut_probe_draw_(&draw_self, NULL, lnv_rect(0.0f, 0.0f, 40.0f, 40.0f));
        f.ui->in_draw = false;
    }

    LNV_CHECK(ps->measure_hits > 0u);
    LNV_CHECK(ps->arrange_hits > 0u);
    LNV_CHECK(ps->draw_hits > 0u);
    LNV_CHECK(ps->all_writes_rejected);
    LNV_CHECK(ps->reads_ok);
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, spare).id, 0u);

    lnv_node_destroy(f.ui, spare);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_dock_space_ui_tree_total_depth_limit(void)
{
    ProFx_ f;
    LnvNode parent, dock, sub_root, sub_cur, ok_root, ok_cur;
    LnvDockPanelDesc d;
    uint32_t i, cnt = 99u;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    /* Place DockSpace at depth 241 under root (root = 0, 240 Panels -> DockSpace at 241). */
    parent = f.root;
    for (i = 0u; i < 240u; ++i) {
        LnvNode p;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, parent, p) == LNV_OK);
        parent = p;
    }
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, parent, dock) == LNV_OK);

    /* Construct a detached subtree of height 20 -> total depth 241 + 1 + 20 = 262 > LNV_UI_MAX_DEPTH (256). */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &sub_root) == LNV_OK);
    sub_cur = sub_root;
    for (i = 0u; i < 20u; ++i) {
        LnvNode child;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, sub_cur, child) == LNV_OK);
        sub_cur = child;
    }

    d = lnv_dock_panel_desc_default();
    d.panel_id = "too_deep_ui_tree";
    d.content = sub_root;
    LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, sub_root).id, 0u);
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 0u);
    lnv_node_destroy(f.ui, sub_root);

    /* Within limit: height 10 -> 241 + 1 + 10 = 252 <= 256 succeeds. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &ok_root) == LNV_OK);
    ok_cur = ok_root;
    for (i = 0u; i < 10u; ++i) {
        LnvNode child;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, ok_cur, child) == LNV_OK);
        ok_cur = child;
    }
    d.panel_id = "within_ui_tree";
    d.content = ok_root;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
    LNV_CHECK_EQ_U64(cnt, 1u);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_dock_space_split_focus_shortcuts_nested_splitter_and_close_sem(void)
{
    ProFx_ f;
    LnvNode dock, pa, pb, pc, btn_a, btn_b;
    LnvDockPanelDesc d;
    DsReenterCtx_ close_ctx;
    char buf[64];
    LnvSemanticId kids[48], s0_sid = {0u}, s1_sid = {0u}, close_a_sid = {0u};
    uint32_t kid_cnt, i;
    LnvSemanticInfo info;
    float s0_before = 0.0f, s1_before = 0.0f, s0_after = 0.0f, s1_after = 0.0f;
    uint32_t close_btn_count = 0u;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn_a) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, pa, btn_a) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn_b) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, pb, btn_b) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pc) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "A";
    d.title_utf8 = "Panel A";
    d.content = pa;
    d.closable = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    d.panel_id = "B";
    d.title_utf8 = "Panel B";
    d.content = pb;
    d.closable = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "A", LNV_DOCK_DROP_RIGHT, 0.5f));

    d.panel_id = "C";
    d.title_utf8 = "Panel C";
    d.content = pc;
    d.closable = false;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "B", LNV_DOCK_DROP_BOTTOM, 0.5f));

    /* Last activated is B, then focus moves into A's descendant button! */
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "B"));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(f.ui, btn_a, LNV_FOCUS_PROGRAM));

    memset(&close_ctx, 0, sizeof(close_ctx));
    close_ctx.ui = f.ui;
    close_ctx.dock = dock;
    LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_PANEL_CLOSE, 0u, ds_reenter_h1_, &close_ctx, NULL));

    /* 1. Ctrl+W while focus is in A MUST request closing A (NOT B)! */
    ds_push_key_(f.ui, (LnvKey)'w', LNV_MOD_CTRL, 24 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(close_ctx.h1_calls, 1u);
    LNV_CHECK(strcmp(close_ctx.h1_seen, "A") == 0);

    /* 2. Consecutive LINEAR Ctrl+Tab across still-visible split groups:
     *    - Forward #1: A -> B (even though B is already active and A remains visible; focus MUST move to B!)
     *    - Forward #2: B -> C (even though B remains visible and C has no focusable child; focus MUST leave B!)
     *    - Reverse #1 (Ctrl+Shift+Tab): C -> B (focus returns to B!)
     *    - Ctrl+W after switching: MUST emit close request ONLY for B! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, dock, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR));
    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "B") == 0);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, btn_b.id);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL, 36 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "C") == 0);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, dock.id);

    ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT, 40 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
    LNV_CHECK(strcmp(buf, "B") == 0);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, btn_b.id);

    close_ctx.h1_seen[0] = '\0';
    ds_push_key_(f.ui, (LnvKey)'w', LNV_MOD_CTRL, 44 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(close_ctx.h1_calls, 2u);
    LNV_CHECK(strcmp(close_ctx.h1_seen, "B") == 0);

    /* 3. Nested splitter focus: focus vertical child splitter S1, press Down -> S1 moves, S0 stays fixed! */
    kid_cnt = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(dock), kids, 48u);
    for (i = 0u; i < kid_cnt && i < 48u; ++i) {
        info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(f.ui, kids[i], &info) != LNV_OK) continue;
        if (info.base.role == LNV_ROLE_SPLITTER) {
            if ((info.flags & LNV_SEM_FLAG_VERTICAL) != 0u) {
                s0_sid = kids[i]; /* vertical divider line = horizontal left/right split */
                s0_before = info.base.value;
            } else if ((info.flags & LNV_SEM_FLAG_HORIZONTAL) != 0u) {
                s1_sid = kids[i]; /* horizontal divider line = vertical top/bottom split */
                s1_before = info.base.value;
            }
        }
        if (info.base.role == LNV_ROLE_BUTTON) {
            close_btn_count++;
            if (info.controls.node.id == pa.id) {
                close_a_sid = kids[i];
            }
        }
    }
    LNV_REQUIRE(s0_sid.node.id != 0u && s1_sid.node.id != 0u);
    LNV_CHECK_EQ_U64(close_btn_count, 2u); /* A & B are closable; C is not */
    LNV_REQUIRE(close_a_sid.node.id != 0u);

    /* Semantic close button CLICK raises onPanelClose for A without auto-removing A. */
    close_ctx.h1_seen[0] = '\0';
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, close_a_sid, LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK_EQ_U64(close_ctx.h1_calls, 3u);
    LNV_CHECK(strcmp(close_ctx.h1_seen, "A") == 0);
    {
        uint32_t cnt = 0u;
        LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
        LNV_CHECK_EQ_U64(cnt, 3u);
    }

    /* Focus nested splitter S1 and press Down arrow -> adjusts S1, leaves root S0 unchanged! */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, s1_sid, LNV_SEM_ACTION_FOCUS, NULL));
    ds_push_key_(f.ui, LNV_KEY_DOWN, 0u, 48 * LNV_NS_PER_MS);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, s0_sid, &info));
    s0_after = info.base.value;
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, s1_sid, &info));
    s1_after = info.base.value;
    LNV_CHECK(fabsf(s0_after - s0_before) < 1e-4f);
    LNV_CHECK(s1_after > s1_before + 0.04f);

    /* 4. Non-drag keyboard merge to center (Ctrl+Shift+M): merges focused B into center group (A). */
    LNV_CHECK_OK(lnv_node_focus(f.ui, btn_b, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, (LnvKey)'m', LNV_MOD_CTRL | LNV_MOD_SHIFT, 64 * LNV_NS_PER_MS);
    /* After merging B into A's center group, B's old right-top split collapses, leaving only 1 splitter (S0)! */
    {
        uint32_t splitters_left = 0u;
        kid_cnt = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(dock), kids, 48u);
        for (i = 0u; i < kid_cnt && i < 48u; ++i) {
            info = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(f.ui, kids[i], &info) == LNV_OK && info.base.role == LNV_ROLE_SPLITTER) {
                splitters_left++;
            }
        }
        LNV_CHECK_EQ_U64(splitters_left, 1u);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct DsCtrlTabReenterCtx_ {
    LnvUi *ui;
    LnvNode dock;
    int mode; /* 1=rebuild target B on FOCUS_LOST, 2=destroy dock on FOCUS_LOST, 3=remove B on FOCUS_LOST, 4=remove B + activate C on FOCUS_GAINED */
    uint32_t cb_calls;
    uint32_t active_events;
    uint32_t events_at_cb_end;
    char last_active[64];
} DsCtrlTabReenterCtx_;

static void ds_ctrl_tab_reenter_on_active_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsCtrlTabReenterCtx_ *ctx = (DsCtrlTabReenterCtx_ *)user;
    const LnvDockEventArgs *args = (const LnvDockEventArgs *)ev->args;
    LNV_UNUSED(ui);
    ctx->active_events++;
    if (args != NULL && args->panel_id != NULL) {
        size_t len = strlen(args->panel_id);
        if (len >= sizeof(ctx->last_active)) len = sizeof(ctx->last_active) - 1u;
        memcpy(ctx->last_active, args->panel_id, len);
        ctx->last_active[len] = '\0';
    }
}

static void ds_ctrl_tab_reenter_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsCtrlTabReenterCtx_ *ctx = (DsCtrlTabReenterCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ctx->cb_calls++;
    if (ctx->mode == 1) {
        LnvNode pb2;
        LnvDockPanelDesc d = lnv_dock_panel_desc_default();
        (void)lnv_dock_space_remove_panel(ctx->ui, ctx->dock, "B");
        if (lnv_node_create(ctx->ui, LNV_WIDGET_PANEL, &pb2) == LNV_OK) {
            d.panel_id = "B";
            d.title_utf8 = "Panel B Rebuilt";
            d.content = pb2;
            (void)lnv_dock_space_add_panel(ctx->ui, ctx->dock, &d, "A", LNV_DOCK_DROP_RIGHT, 0.5f);
        }
    } else if (ctx->mode == 2) {
        lnv_node_destroy(ctx->ui, ctx->dock);
    } else if (ctx->mode == 3) {
        (void)lnv_dock_space_remove_panel(ctx->ui, ctx->dock, "B");
    } else if (ctx->mode == 4) {
        (void)lnv_dock_space_remove_panel(ctx->ui, ctx->dock, "B");
        (void)lnv_dock_space_activate_panel(ctx->ui, ctx->dock, "C");
    }
    ctx->events_at_cb_end = ctx->active_events;
}

static void test_pro_dock_space_ctrl_tab_cross_group_focus_reentrancy(void)
{
    int pass;
    /* pass 0..3: B is NOT active (A active -> Ctrl+Tab to B triggers changed=true + focus transfer);
     * pass 4..7: B IS ALREADY active (A focused -> Ctrl+Tab to B triggers changed=false + focus transfer). */
    for (pass = 0; pass < 8; ++pass) {
        int mode = (pass % 4) + 1;
        bool b_already_active = (pass >= 4);
        ProFx_ f;
        LnvNode dock, pa, pb, pc, btn_a, btn_b;
        LnvDockPanelDesc d;
        DsCtrlTabReenterCtx_ ctx;

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn_a) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, pa, btn_a) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn_b) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, pb, btn_b) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pc) == LNV_OK);

        d = lnv_dock_panel_desc_default();
        d.panel_id = "A";
        d.content = pa;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "B";
        d.content = pb;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "A", LNV_DOCK_DROP_RIGHT, 0.5f));
        d.panel_id = "C";
        d.content = pc;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "B", LNV_DOCK_DROP_BOTTOM, 0.5f));

        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, b_already_active ? "B" : "A"));
        rt_step_(f.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, btn_a, LNV_FOCUS_PROGRAM));

        memset(&ctx, 0, sizeof(ctx));
        ctx.ui = f.ui;
        ctx.dock = dock;
        ctx.mode = mode;
        LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u,
                                 ds_ctrl_tab_reenter_on_active_, &ctx, NULL));
        if (mode == 4) {
            LNV_CHECK_OK(lnv_node_on(f.ui, btn_b, LNV_UI_EVENT_FOCUS_GAINED, 0u,
                                     ds_ctrl_tab_reenter_cb_, &ctx, NULL));
        } else {
            LNV_CHECK_OK(lnv_node_on(f.ui, btn_a, LNV_UI_EVENT_FOCUS_LOST, 0u,
                                     ds_ctrl_tab_reenter_cb_, &ctx, NULL));
        }

        LNV_CHECK_OK(lnv_node_set_enum(f.ui, dock, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR));
        ds_push_key_(f.ui, LNV_KEY_TAB, LNV_MOD_CTRL, 32 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(ctx.cb_calls, 1u);
        /* Outer interrupted Ctrl+Tab MUST NOT emit any stale onActivePanelChange after callback returns! */
        LNV_CHECK_EQ_U64(ctx.active_events, ctx.events_at_cb_end);

        if (mode == 1) {
            uint32_t cnt = 0u;
            LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
            LNV_CHECK_EQ_U64(cnt, 3u);
        } else if (mode == 2) {
            uint32_t cnt = 0u;
            LNV_CHECK_EQ_INT(lnv_dock_space_panel_count(f.ui, dock, &cnt), LNV_ERR_STALE_HANDLE);
        } else if (mode == 3) {
            uint32_t cnt = 0u;
            LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
            LNV_CHECK_EQ_U64(cnt, 2u);
            LNV_CHECK(strcmp(ctx.last_active, "B") != 0);
        } else {
            char cur[64];
            uint32_t cnt = 0u;
            LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
            LNV_CHECK_EQ_U64(cnt, 2u);
            LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, cur, sizeof(cur), NULL));
            LNV_CHECK(strcmp(cur, "C") == 0);
            LNV_CHECK(strcmp(ctx.last_active, "C") == 0);
        }

        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void test_pro_dock_space_padding_rtl_geometry_and_pointer_hit(void)
{
    int dir_idx;
    for (dir_idx = 0; dir_idx < 2; ++dir_idx) {
        ProFx_ f;
        LnvNode outer, dock, pa, pb;
        LnvDockPanelDesc d;
        LnvValue pv;
        LnvRect dock_wb, pa_wb;
        DsReenterCtx_ close_ctx;
        char buf[64];
        bool is_rtl = (dir_idx == 1);
        float expected_content_w, expected_content_h;
        float tab_a_x, tab_b_x, close_a_x, tab_y;

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.root, LNV_PROP_DIRECTION, is_rtl ? 2u : 1u));

        /* Nested offset outer container + non-zero DockSpace padding & borderThickness. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, outer) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_WIDTH, lnv_length_dp(520.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(360.0f)));
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness(30.0f, 20.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &pv));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, outer, dock) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(440.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
        pv.u.thickness = lnv_thickness(16.0f, 12.0f, 20.0f, 10.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, dock, LNV_PROP_PADDING, &pv));
        pv.u.thickness = lnv_thickness(2.0f, 2.0f, 2.0f, 2.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, dock, LNV_PROP_BORDER_THICKNESS, &pv));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "tab_a";
        d.title_utf8 = "Tab A";
        d.content = pa;
        d.closable = true;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "tab_b";
        d.title_utf8 = "Tab B";
        d.content = pb;
        d.closable = true;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "tab_a", LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "tab_a"));
        rt_step_(f.ui, 16 * LNV_NS_PER_MS);

        dock_wb = lnv_node_window_bounds(f.ui, dock);
        pa_wb = lnv_node_window_bounds(f.ui, pa);
        /* Insets deducted ONCE by ui_layout: left=18, top=14, right=22, bottom=12 -> 400 x 274 inner, minus 28 tab bar = 246. */
        expected_content_w = 440.0f - (16.0f + 20.0f + 4.0f);
        expected_content_h = 300.0f - (12.0f + 10.0f + 4.0f) - 28.0f;
        LNV_CHECK(fabsf(pa_wb.w - expected_content_w) < 1.5f);
        LNV_CHECK(fabsf(pa_wb.h - expected_content_h) < 1.5f);
        LNV_CHECK(fabsf(pa_wb.x - (dock_wb.x + 18.0f)) < 1.5f);
        LNV_CHECK(fabsf(pa_wb.y - (dock_wb.y + 14.0f + 28.0f)) < 1.5f);

        /* Inner tab bar starts at dock_wb.x + 18, width 400 -> 2 tabs of 200dp each.
         * LTR: tab_a=[18, 218), tab_b=[218, 418), tab_a close near 218-12=206.
         * RTL: tab_a=[218, 418), tab_b=[18, 218), tab_a close near 218+12=230. */
        tab_y = dock_wb.y + 14.0f + 14.0f;
        tab_a_x = is_rtl ? (dock_wb.x + 318.0f) : (dock_wb.x + 118.0f);
        tab_b_x = is_rtl ? (dock_wb.x + 118.0f) : (dock_wb.x + 318.0f);
        close_a_x = is_rtl ? (dock_wb.x + 218.0f + 12.0f) : (dock_wb.x + 218.0f - 12.0f);

        memset(&close_ctx, 0, sizeof(close_ctx));
        close_ctx.ui = f.ui;
        close_ctx.dock = dock;
        LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_PANEL_CLOSE, 0u, ds_reenter_h1_, &close_ctx, NULL));

        /* Click Tab B -> activates tab_b. */
        pro_push_click_(f.ui, tab_b_x, tab_y, 32 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
        LNV_CHECK(strcmp(buf, "tab_b") == 0);

        /* Click Tab A body -> activates tab_a. */
        pro_push_click_(f.ui, tab_a_x, tab_y, 48 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, buf, sizeof(buf), NULL));
        LNV_CHECK(strcmp(buf, "tab_a") == 0);

        /* Click Tab A close button -> raises onPanelClose for tab_a! */
        pro_push_click_(f.ui, close_a_x, tab_y, 64 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(close_ctx.h1_calls, 1u);
        LNV_CHECK(strcmp(close_ctx.h1_seen, "tab_a") == 0);

        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void test_pro_tree_view_pointer_reentrancy_offset_scroll_rtl(void)
{
    int dir_idx;
    /* Part A: Nested offset parent + padding + scrollOffset + LTR/RTL + leaf click */
    for (dir_idx = 0; dir_idx < 2; ++dir_idx) {
        ProFx_ f;
        LnvNode outer, inner, tv;
        TestTree100k_ model;
        LnvTreeViewDelegate del;
        LnvValue pv;
        LnvRect wb;
        uint32_t vis = 0u;
        float gx, body_x, row_y;
        bool is_rtl = (dir_idx == 1);

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.root, LNV_PROP_DIRECTION, is_rtl ? 2u : 1u));
        /* Two-level nested offset so window_bounds != tv->layout.bounds! */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, outer) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(280.0f)));
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness(50.0f, 60.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &pv));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &inner) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, outer, inner) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        pv.u.thickness = lnv_thickness(10.0f, 10.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, inner, LNV_PROP_PADDING, &pv));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, inner, tv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
        /* Scroll down 1 row (28dp) so visible row 0 at y=0..28 is top item #2 (id=2). */
        LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 28.0f));

        memset(&model, 0, sizeof(model));
        model.base.vtbl = &tt100k_vtbl_;
        model.top_count = 6u;
        model.children_per_top = 2u; /* ids 1..6 each have 2 leaf children */
        del = lnv_tree_view_delegate_default();
        del.create_item = tt100k_create_item_;
        del.bind_item = tt100k_bind_item_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &model.base));
        rt_step_(f.ui, 16 * LNV_NS_PER_MS);

        wb = lnv_node_window_bounds(f.ui, tv);
        LNV_CHECK(wb.x >= 59.0f && wb.y >= 69.0f);
        gx = is_rtl ? (wb.x + wb.w - 20.0f) : (wb.x + 12.0f); /* the scrollbar is at the right */
        body_x = is_rtl ? (wb.x + 60.0f) : (wb.x + 100.0f);
        row_y = wb.y + 14.0f; /* first visible row (id=2 due to 28dp scroll) */

        /* Click body outside disclosure chevron: selects without expanding */
        pro_push_click_(f.ui, body_x, row_y, 32 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
        LNV_CHECK_EQ_U64(vis, 6u);

        /* Click disclosure chevron: expands id=2 (+2 children -> 8 rows) */
        pro_push_click_(f.ui, gx, row_y, 48 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
        LNV_CHECK_EQ_U64(vis, 8u);

        /* Click leaf child row (row_y + 28dp): stays 8 rows */
        pro_push_click_(f.ui, gx, row_y + 28.0f, 64 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
        LNV_CHECK_EQ_U64(vis, 8u);

        /* Click disclosure chevron again: collapses id=2 (back to 6 rows) */
        pro_push_click_(f.ui, gx, row_y, 80 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
        LNV_CHECK_EQ_U64(vis, 6u);

        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Part B: Reentrancy in SELECTION_CHANGE:
     * 1 = unbind + immediately free heap-allocated model (no dangling pointer compare),
     * 2 = replace with another model having the same node id=1,
     * 3 = destroy TreeView node,
     * 4 = same-model RESET notification + synchronous visible_count rebuild (clears tree_dirty). */
    {
        int mode;
        for (mode = 1; mode <= 4; ++mode) {
            ProFx_ f;
            LnvNode tv;
            TestTree100k_ model1, model2;
            TestTree100k_ *heap_model = NULL;
            LnvTreeViewDelegate del;
            TvReenterCtx_ rc;
            LnvRect wb;

            LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));

            memset(&model1, 0, sizeof(model1));
            model1.base.vtbl = &tt100k_vtbl_;
            model1.top_count = 3u;
            model1.children_per_top = 2u;

            memset(&model2, 0, sizeof(model2));
            model2.base.vtbl = &tt100k_vtbl_;
            model2.top_count = 4u;
            model2.children_per_top = 3u; /* Also has node id=1 with children */

            del = lnv_tree_view_delegate_default();
            del.create_item = tt100k_create_item_;
            del.bind_item = tt100k_bind_item_;
            LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
            if (mode == 1) {
                heap_model = (TestTree100k_ *)calloc(1u, sizeof(TestTree100k_));
                LNV_REQUIRE(heap_model != NULL);
                heap_model->base.vtbl = &tt100k_vtbl_;
                heap_model->top_count = 3u;
                heap_model->children_per_top = 2u;
                LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &heap_model->base));
            } else {
                LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &model1.base));
            }
            rt_step_(f.ui, 16 * LNV_NS_PER_MS);

            memset(&rc, 0, sizeof(rc));
            rc.ui = f.ui;
            rc.tv = tv;
            rc.active_model = &model1;
            rc.heap_model = heap_model;
            rc.replacement_model = &model2.base;
            rc.mode = mode;
            LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_SELECTION_CHANGE, 0u, tv_reenter_on_sel_, &rc, NULL));

            wb = lnv_node_window_bounds(f.ui, tv);
            /* Click directly on node 1's disclosure chevron -> triggers SELECTION_CHANGE -> mutates/destroys */
            pro_push_click_(f.ui, wb.x + 12.0f, wb.y + 14.0f, 32 * LNV_NS_PER_MS);
            LNV_CHECK(rc.calls == 1u);

            if (mode == 1) {
                uint32_t vis = 99u;
                LNV_CHECK(rc.heap_model == NULL);
                LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
                LNV_CHECK_EQ_U64(vis, 0u);
            } else if (mode == 2) {
                /* Must NOT expand node 1 on replacement model2! */
                uint32_t vis = 0u;
                LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
                LNV_CHECK_EQ_U64(vis, 4u);
                LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
            } else if (mode == 3) {
                uint32_t vis = 0u;
                LNV_CHECK_EQ_INT(lnv_tree_view_visible_count(f.ui, tv, &vis), LNV_ERR_STALE_HANDLE);
            } else {
                /* Must NOT expand node 1 after same-model reset + synchronous rebuild! */
                uint32_t vis = 0u;
                LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
                LNV_CHECK_EQ_U64(vis, 5u);
                LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
            }

            /* Destroy UI before fallback free so any still-attached heap model survives
             * TreeView unsubscribe in widget_tree_view.c:323-325 if a regression skipped callback. */
            pro_fx_destroy_(&f);
            if (rc.heap_model != NULL) free(rc.heap_model);
            LNV_CHECK(f.stats.live_allocs == 0);
        }
    }
}

static void test_pro_spin_box_offset_rtl_pointer_and_semantics(void)
{
    int dir_idx;
    for (dir_idx = 0; dir_idx < 2; ++dir_idx) {
        ProFx_ f;
        LnvNode outer, sb, sb_narrow, sb_tiny;
        LnvValue pv;
        LnvRect wb;
        LnvSemanticInfo inc_info, dec_info;
        LnvSemanticId inc_sid, dec_sid, hit_sid;
        double val = 0.0;
        bool is_rtl = (dir_idx == 1);
        float step_x, edit_x;

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.root, LNV_PROP_DIRECTION, is_rtl ? 2u : 1u));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, outer) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(240.0f)));
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness(120.0f, 80.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &pv));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, outer, sb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb, 0.0, 100.0, 1.0, 1u));
        LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 10.0));
        rt_step_(f.ui, 16 * LNV_NS_PER_MS);

        wb = lnv_node_window_bounds(f.ui, sb);
        LNV_CHECK(wb.x >= 119.0f && wb.y >= 79.0f);

        /* Verify semantic virtual child bounds_dip match LTR (right) / RTL (left) */
        {
            LnvSemanticId kids[4];
            uint32_t nk = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(sb), kids, 4u);
            LNV_REQUIRE(nk == 2u);
            inc_sid = kids[0];
            dec_sid = kids[1];
        }
        inc_info = lnv_semantic_info_init();
        dec_info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, inc_sid, &inc_info));
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, dec_sid, &dec_info));

        if (!is_rtl) {
            LNV_CHECK(fabsf(inc_info.bounds_dip.x - (wb.x + wb.w - 22.0f)) < 1.0f);
            LNV_CHECK(fabsf(dec_info.bounds_dip.x - (wb.x + wb.w - 22.0f)) < 1.0f);
        } else {
            LNV_CHECK(fabsf(inc_info.bounds_dip.x - wb.x) < 1.0f);
            LNV_CHECK(fabsf(dec_info.bounds_dip.x - wb.x) < 1.0f);
        }
        LNV_CHECK(fabsf(inc_info.bounds_dip.y - wb.y) < 1.0f);
        LNV_CHECK(fabsf(dec_info.bounds_dip.y - (wb.y + wb.h * 0.5f)) < 1.0f);

        step_x = is_rtl ? (wb.x + 11.0f) : (wb.x + wb.w - 11.0f);
        edit_x = is_rtl ? (wb.x + wb.w - 40.0f) : (wb.x + 40.0f);

        /* Verify semantic hit-testing matches draw & pointer */
        hit_sid = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(step_x, wb.y + 8.0f));
        LNV_CHECK(hit_sid.node.id == sb.id && hit_sid.sub_id == 1u);
        hit_sid = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(step_x, wb.y + 24.0f));
        LNV_CHECK(hit_sid.node.id == sb.id && hit_sid.sub_id == 2u);
        hit_sid = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(edit_x, wb.y + 16.0f));
        LNV_CHECK(hit_sid.node.id == sb.id && hit_sid.sub_id == 0u);

        /* Real pointer clicks: upper increments (10->11), lower decrements (11->10), edit area leaves 10 */
        pro_push_click_(f.ui, step_x, wb.y + 8.0f, 32 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 11.0) < 1e-6);

        pro_push_click_(f.ui, step_x, wb.y + 24.0f, 48 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 10.0) < 1e-6);

        pro_push_click_(f.ui, edit_x, wb.y + 16.0f, 64 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 10.0) < 1e-6);

        /* Narrow SpinBox (24dp wide -> 12dp stepper) & ultra-narrow (10dp -> no steppers) */
        lnv_node_destroy(f.ui, sb);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb_narrow) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, outer, sb_narrow) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb_narrow, LNV_PROP_WIDTH, lnv_length_dp(24.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb_narrow, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
        LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb_narrow, 0.0, 100.0, 1.0, 0u));
        LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb_narrow, 5.0));
        rt_step_(f.ui, 80 * LNV_NS_PER_MS);
        wb = lnv_node_window_bounds(f.ui, sb_narrow);
        {
            LnvSemanticId kids[4];
            uint32_t nk = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(sb_narrow), kids, 4u);
            LNV_REQUIRE(nk == 2u);
            inc_sid = kids[0];
        }
        inc_info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, inc_sid, &inc_info));
        LNV_CHECK(fabsf(inc_info.bounds_dip.w - 12.0f) < 1.0f);
        pro_push_click_(f.ui, inc_info.bounds_dip.x + 6.0f, inc_info.bounds_dip.y + 6.0f, 96 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb_narrow, &val));
        LNV_CHECK(fabs(val - 6.0) < 1e-6);

        lnv_node_destroy(f.ui, sb_narrow);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb_tiny) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, outer, sb_tiny) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb_tiny, LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb_tiny, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
        LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb_tiny, 0.0, 100.0, 1.0, 0u));
        LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb_tiny, 5.0));
        rt_step_(f.ui, 112 * LNV_NS_PER_MS);
        wb = lnv_node_window_bounds(f.ui, sb_tiny);
        pro_push_click_(f.ui, wb.x + 5.0f, wb.y + 6.0f, 128 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb_tiny, &val));
        LNV_CHECK(fabs(val - 5.0) < 1e-6);

        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void test_pro_dock_space_layout_json_roundtrip_and_fallback(void)
{
    ProFx_ f;
    LnvNode dock, p_ed, p_srch, p_out, p_con;
    LnvDockPanelDesc d;
    LnvStrBuf saved1, saved2;
    char act[64];
    uint32_t cnt = 0u;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

    /* Empty DockSpace save & load round-trip. */
    lnv_strbuf_init(&saved1, &f.alloc);
    lnv_strbuf_init(&saved2, &f.alloc);
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved1));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&saved1),
                     "{\"version\":1,\"active\":null,\"default_center\":null,\"root\":null,\"floating\":[]}") == 0);
    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved1), saved1.len));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

    /* Build nested H/V splits + multi-tab group. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_ed) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_srch) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_out) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_con) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "editor";  d.content = p_ed;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d.panel_id = "search";  d.content = p_srch;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_CENTER, 0.5f));
    d.panel_id = "outline"; d.content = p_out;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_RIGHT, 0.25f));
    d.panel_id = "console"; d.content = p_con;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_BOTTOM, 0.35f));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "search"));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

    /* Save layout, scramble workspace, reload saved layout, and confirm byte-identical idempotence. */
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved1));
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "outline", "console", LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "console"));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved1), saved1.len));
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, act, sizeof(act), NULL));
    LNV_CHECK(strcmp(act, "search") == 0);
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved2));
    LNV_CHECK(saved1.len == saved2.len && memcmp(lnv_strbuf_cstr(&saved1), lnv_strbuf_cstr(&saved2), saved1.len) == 0);

    /* Unknown panels ignored (pruning empty splits) + omitted registered panels fall back to default center.
     * On a host without create_floating_window, a floating entry referencing a registered panel fails
     * atomically with LNV_ERR_UNSUPPORTED, while an unknown-only floating entry is ignored cleanly. */
    {
        const char *reg_float_js =
            "{\"version\":1,\"active\":\"ghost_active\","
            "\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.4,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"ghost_1\",\"editor\"],\"active\":1},"
            "\"second\":{\"type\":\"tabs\",\"panels\":[\"ghost_2\"],\"active\":0}},"
            "\"floating\":[{\"x\":10,\"y\":20,\"w\":300,\"h\":200,"
            "\"root\":{\"type\":\"tabs\",\"panels\":[\"console\"],\"active\":0}}]}";
        const char *partial_js =
            "{\"version\":1,\"active\":\"ghost_active\","
            "\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.4,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"ghost_1\",\"editor\"],\"active\":1},"
            "\"second\":{\"type\":\"tabs\",\"panels\":[\"ghost_2\"],\"active\":0}},"
            "\"floating\":[{\"x\":10,\"y\":20,\"w\":300,\"h\":200,"
            "\"root\":{\"type\":\"tabs\",\"panels\":[\"ghost_float\"],\"active\":0}}]}";
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, reg_float_js, strlen(reg_float_js)),
                         LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, partial_js, strlen(partial_js)));
        rt_step_(f.ui, 48 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
        LNV_CHECK_EQ_U64(cnt, 4u);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, p_ed).id, dock.id);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, p_srch).id, dock.id);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, p_out).id, dock.id);
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, p_con).id, dock.id);
        /* Reloading root:null also keeps all 4 registered panels safely in default center group. */
        {
            const char *null_root = "{\"version\":1,\"root\":null,\"floating\":[]}";
            LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, null_root, strlen(null_root)));
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            LNV_CHECK_OK(lnv_dock_space_panel_count(f.ui, dock, &cnt));
            LNV_CHECK_EQ_U64(cnt, 4u);
        }
    }

    lnv_strbuf_destroy(&saved1);
    lnv_strbuf_destroy(&saved2);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* T5-PAR-03 changed the code that reads and writes JSON. This text was written before; it is read, and written again. */
static void test_pro_dock_space_layout_json_of_before(void)
{
    static const char before[] =
        "{\"version\":1,\"active\":\"b\",\"default_center\":\"a\",\"root\":{\"type\":\"split\",\"vertical\":false,"
        "\"ratio\":0.30000001192092896,\"first\":{\"type\":\"tabs\",\"panels\":[\"a\"],\"active\":0},"
        "\"second\":{\"type\":\"tabs\",\"panels\":[\"\xE4\xBD\xA0\\\"\",\"b\"],\"active\":1}},\"floating\":[]}";
    static const char *const ids[3] = {"a", "b", "\xE4\xBD\xA0\""};
    ProFx_ f;
    LnvNode dock, content;
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    LnvStrBuf saved;
    uint32_t i;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    for (i = 0u; i < 3u; ++i) {
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &content) == LNV_OK);
        d.panel_id = ids[i];
        d.content = content;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    }
    lnv_strbuf_init(&saved, &f.alloc);
    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, before, sizeof(before) - 1u));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&saved), before) == 0);
    lnv_strbuf_destroy(&saved);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_dock_space_layout_json_malformed_and_atomic_rollback(void)
{
    ProFx_ f;
    LnvNode dock, pa, pb, pc;
    LnvDockPanelDesc d;
    LnvStrBuf baseline, check_sb;
    size_t i;

    static const struct {
        const char *json;
        LnvResult expected;
    } bad_cases[] = {
        {"", LNV_ERR_INVALID_DATA},
        {"not json", LNV_ERR_INVALID_DATA},
        {"[]", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":null} trailing", LNV_ERR_INVALID_DATA},
        {"{\"version\":0,\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":2,\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1.0,\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":\"1\",\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":null,\"extra\":true}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"version\":1,\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"ver\\u0073ion\":1,\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"a\":1,\"b\":2,\"c\":3,\"d\":4,\"e\":5,\"f\":6}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"active\":\"\",\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"active\":\"a\\u0000b\",\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"active\":\"a\\u0007b\",\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"active\":\"a\\u007fb\",\"root\":null}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"unknown\"}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.049,"
         "\"first\":{\"type\":\"tabs\",\"panels\":[\"a\"]},\"second\":{\"type\":\"tabs\",\"panels\":[\"b\"]}}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.951,"
         "\"first\":{\"type\":\"tabs\",\"panels\":[\"a\"]},\"second\":{\"type\":\"tabs\",\"panels\":[\"b\"]}}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":-0.5,"
         "\"first\":{\"type\":\"tabs\",\"panels\":[\"a\"]},\"second\":{\"type\":\"tabs\",\"panels\":[\"b\"]}}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.5,\"first\":null,\"second\":null}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\",\"a\"],\"active\":0}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"ghost\",\"ghost\"],\"active\":0}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\",\"b\"],\"active\":2}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\",\"b\"],\"active\":-1}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\\u0000x\"],\"active\":0}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"],\"panels\":[\"b\"]}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"],\"pan\\u0065ls\":[\"b\"]}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"]},"
         "\"floating\":[{\"x\":0,\"y\":0,\"w\":100,\"h\":100,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"]}}]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":0,\"h\":100,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"]}}]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"root\":null,\"floating\":\"not_array\"}", LNV_ERR_INVALID_DATA},
    };

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pc) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "a"; d.content = pa;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d.panel_id = "b"; d.content = pb;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "a", LNV_DOCK_DROP_RIGHT, 0.3f));
    d.panel_id = "c"; d.content = pc;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "b", LNV_DOCK_DROP_BOTTOM, 0.6f));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "b"));

    lnv_strbuf_init(&baseline, &f.alloc);
    lnv_strbuf_init(&check_sb, &f.alloc);
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &baseline));

    LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, NULL, 10u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dock_space_save_layout(f.ui, dock, NULL), LNV_ERR_INVALID_ARGUMENT);

    for (i = 0u; i < sizeof(bad_cases) / sizeof(bad_cases[0]); ++i) {
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, bad_cases[i].json, strlen(bad_cases[i].json)),
                         bad_cases[i].expected);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
        LNV_CHECK(baseline.len == check_sb.len &&
                  memcmp(lnv_strbuf_cstr(&baseline), lnv_strbuf_cstr(&check_sb), baseline.len) == 0);
    }

    /* Hard limits: byte size > 256 KiB, panel_id > 128 B, nesting depth > 32, floating > 32. */
    {
        char *oversize = (char *)malloc(LNV_DOCK_MAX_JSON_BYTES + 2u);
        LNV_REQUIRE(oversize != NULL);
        memset(oversize, ' ', LNV_DOCK_MAX_JSON_BYTES + 1u);
        oversize[LNV_DOCK_MAX_JSON_BYTES + 1u] = '\0';
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, oversize, LNV_DOCK_MAX_JSON_BYTES + 1u),
                         LNV_ERR_LIMIT_EXCEEDED);
        free(oversize);

        {
            char long_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 2u];
            LnvStrBuf sb;
            memset(long_id, 'x', LNV_DOCK_MAX_PANEL_ID_BYTES + 1u);
            long_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u] = '\0';
            lnv_strbuf_init(&sb, &f.alloc);
            LNV_CHECK_OK(lnv_strbuf_appendf(&sb, "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"%s\"]}}", long_id));
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&sb), sb.len),
                             LNV_ERR_LIMIT_EXCEEDED);
            lnv_strbuf_destroy(&sb);
        }

        {
            LnvStrBuf sb;
            uint32_t k;
            lnv_strbuf_init(&sb, &f.alloc);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "{\"version\":1,\"root\":"));
            for (k = 0u; k < LNV_DOCK_MAX_DEPTH; ++k) {
                LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "{\"type\":\"split\",\"vertical\":false,\"ratio\":0.5,\"first\":{\"type\":\"tabs\",\"panels\":[]},\"second\":"));
            }
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "{\"type\":\"tabs\",\"panels\":[\"a\"]}"));
            for (k = 0u; k < LNV_DOCK_MAX_DEPTH; ++k) {
                LNV_CHECK_OK(lnv_strbuf_append_char(&sb, '}'));
            }
            LNV_CHECK_OK(lnv_strbuf_append_char(&sb, '}'));
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&sb), sb.len),
                             LNV_ERR_LIMIT_EXCEEDED);
            lnv_strbuf_destroy(&sb);
        }

        {
            LnvStrBuf sb;
            uint32_t k;
            lnv_strbuf_init(&sb, &f.alloc);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "{\"version\":1,\"root\":null,\"floating\":["));
            for (k = 0u; k < 33u; ++k) {
                if (k > 0u) LNV_CHECK_OK(lnv_strbuf_append_char(&sb, ','));
                LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "{\"x\":0,\"y\":0,\"w\":100,\"h\":100,\"root\":{\"type\":\"tabs\",\"panels\":[]}}"));
            }
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "]}"));
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&sb), sb.len),
                             LNV_ERR_LIMIT_EXCEEDED);
            lnv_strbuf_destroy(&sb);
        }

        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
        LNV_CHECK(baseline.len == check_sb.len &&
                  memcmp(lnv_strbuf_cstr(&baseline), lnv_strbuf_cstr(&check_sb), baseline.len) == 0);
    }

    /* Boundary valid ratios 0.05 and 0.95 must succeed cleanly. */
    {
        const char *edge_ratio =
            "{\"version\":1,\"active\":\"a\",\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.05,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"a\"],\"active\":0},"
            "\"second\":{\"type\":\"split\",\"vertical\":true,\"ratio\":0.95,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"b\"],\"active\":0},"
            "\"second\":{\"type\":\"tabs\",\"panels\":[\"c\"],\"active\":0}}},\"floating\":[]}";
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, edge_ratio, strlen(edge_ratio)));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
    }

    lnv_strbuf_destroy(&baseline);
    lnv_strbuf_destroy(&check_sb);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct DsLoadReenterCtx_ {
    LnvUi *ui;
    LnvNode dock;
    uint32_t layout_events;
    uint32_t focus_lost_calls;
    bool destroy_dock;
} DsLoadReenterCtx_;

static void ds_load_on_focus_lost_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsLoadReenterCtx_ *ctx = (DsLoadReenterCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ctx->focus_lost_calls++;
    if (ctx->destroy_dock) {
        lnv_node_destroy(ctx->ui, ctx->dock);
    } else {
        (void)lnv_dock_space_remove_panel(ctx->ui, ctx->dock, "b");
    }
}

static void ds_load_on_layout_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DsLoadReenterCtx_ *ctx = (DsLoadReenterCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ctx->layout_events++;
}

static void test_pro_dock_space_layout_json_oom_and_reentrancy(void)
{
    /* Part 1: OOM sweep on save_layout (preserves sentinel) and load_layout (preserves old layout). */
    {
        ProFx_ f;
        LnvNode dock, pa, pb, pc;
        LnvDockPanelDesc d;
        LnvStrBuf baseline, target_js, check_sb;
        int k;

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pc) == LNV_OK);

        d = lnv_dock_panel_desc_default();
        d.panel_id = "a"; d.content = pa;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "b"; d.content = pb;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "a", LNV_DOCK_DROP_RIGHT, 0.4f));
        d.panel_id = "c"; d.content = pc;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "b", LNV_DOCK_DROP_BOTTOM, 0.5f));

        lnv_strbuf_init(&baseline, &f.alloc);
        lnv_strbuf_init(&target_js, &f.alloc);
        lnv_strbuf_init(&check_sb, &f.alloc);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &baseline));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&target_js,
            "{\"version\":1,\"active\":\"c\",\"root\":{\"type\":\"split\",\"vertical\":true,\"ratio\":0.25,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"c\",\"a\"],\"active\":0},"
            "\"second\":{\"type\":\"tabs\",\"panels\":[\"b\"],\"active\":0}},\"floating\":[]}"));

        /* save_layout OOM sweep: caller out_json retains sentinel on OOM. */
        for (k = 0; k < 24; ++k) {
            LnvStrBuf out_sb;
            LnvResult sr;
            lnv_strbuf_init(&out_sb, &f.alloc);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&out_sb, "SENTINEL"));
            f.stats.fail_after = k;
            sr = lnv_dock_space_save_layout(f.ui, dock, &out_sb);
            f.stats.fail_after = -1;
            if (sr == LNV_ERR_OUT_OF_MEMORY) {
                LNV_CHECK(strcmp(lnv_strbuf_cstr(&out_sb), "SENTINEL") == 0);
            } else {
                LNV_CHECK_OK(sr);
                LNV_CHECK(out_sb.len == baseline.len);
                lnv_strbuf_destroy(&out_sb);
                break;
            }
            lnv_strbuf_destroy(&out_sb);
        }

        /* load_layout OOM sweep: every OOM leaves baseline intact and leaks zero allocations. */
        for (k = 0; k < 48; ++k) {
            LnvResult lr;
            f.stats.fail_after = k;
            lr = lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&target_js), target_js.len);
            f.stats.fail_after = -1;
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            if (lr == LNV_ERR_OUT_OF_MEMORY) {
                LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
                LNV_CHECK(baseline.len == check_sb.len &&
                          memcmp(lnv_strbuf_cstr(&baseline), lnv_strbuf_cstr(&check_sb), baseline.len) == 0);
            } else {
                LNV_CHECK_OK(lr);
                break;
            }
        }

        lnv_strbuf_destroy(&baseline);
        lnv_strbuf_destroy(&target_js);
        lnv_strbuf_destroy(&check_sb);
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Part 2: Reentrant mutation & dock destruction inside FOCUS_LOST triggered by load_layout. */
    {
        int mode;
        for (mode = 0; mode < 2; ++mode) {
            ProFx_ f;
            LnvNode dock, pa, pb, btn_a;
            LnvDockPanelDesc d;
            DsLoadReenterCtx_ ctx;
            const char *hide_a_js =
                "{\"version\":1,\"active\":\"b\",\"root\":{\"type\":\"tabs\",\"panels\":[\"a\",\"b\"],\"active\":1},\"floating\":[]}";

            LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn_a) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(f.ui, pa, btn_a) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);

            d = lnv_dock_panel_desc_default();
            d.panel_id = "a"; d.content = pa;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
            d.panel_id = "b"; d.content = pb;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "a", LNV_DOCK_DROP_RIGHT, 0.5f));
            rt_step_(f.ui, 16 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_focus(f.ui, btn_a, LNV_FOCUS_PROGRAM));

            memset(&ctx, 0, sizeof(ctx));
            ctx.ui = f.ui;
            ctx.dock = dock;
            ctx.destroy_dock = (mode == 1);
            LNV_CHECK_OK(lnv_node_on(f.ui, btn_a, LNV_UI_EVENT_FOCUS_LOST, 0u, ds_load_on_focus_lost_, &ctx, NULL));
            LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, ds_load_on_layout_, &ctx, NULL));

            LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, hide_a_js, strlen(hide_a_js)));
            LNV_CHECK_EQ_U64(ctx.focus_lost_calls, 1u);
            if (mode == 1) {
                uint32_t cnt = 0u;
                LNV_CHECK_EQ_INT(lnv_dock_space_panel_count(f.ui, dock, &cnt), LNV_ERR_STALE_HANDLE);
                LNV_CHECK_EQ_U64(ctx.layout_events, 0u);
            } else {
                /* remove_panel("b") inside FOCUS_LOST emitted 1 layout event; outer interrupted load_layout must not emit a 2nd stale one. */
                LNV_CHECK_EQ_U64(ctx.layout_events, 1u);
                LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            }

            pro_fx_destroy_(&f);
            LNV_CHECK(f.stats.live_allocs == 0);
        }
    }
}

static void test_pro_dock_space_layout_json_depth_30_31_32_and_33_reject(void)
{
    uint32_t target_depth;
    for (target_depth = 30u; target_depth <= 32u; ++target_depth) {
        ProFx_ f;
        LnvNode dock, c;
        LnvDockPanelDesc d;
        LnvStrBuf saved1, saved2;
        char prev_id[32] = "d0";
        uint32_t k;

        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c) == LNV_OK);

        d = lnv_dock_panel_desc_default();
        d.panel_id = prev_id;
        d.content = c;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        for (k = 1u; k < target_depth; ++k) {
            char cur_id[32];
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c) == LNV_OK);
            snprintf(cur_id, sizeof(cur_id), "d%u", k);
            d = lnv_dock_panel_desc_default();
            d.panel_id = cur_id;
            d.content = c;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, prev_id, LNV_DOCK_DROP_RIGHT, 0.5f));
            memcpy(prev_id, cur_id, sizeof(prev_id));
        }

        lnv_strbuf_init(&saved1, &f.alloc);
        lnv_strbuf_init(&saved2, &f.alloc);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved1));
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved1), saved1.len));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved2));
        LNV_CHECK(saved1.len == saved2.len &&
                  memcmp(lnv_strbuf_cstr(&saved1), lnv_strbuf_cstr(&saved2), saved1.len) == 0);

        /* At depth 32, also test: valid 32-layer floating subtree passes, while 33-layer root &
         * 33-layer floating subtrees are rejected with LIMIT_EXCEEDED and atomic rollback. */
        if (target_depth == 32u) {
            LnvStrBuf js, check_sb;
            lnv_strbuf_init(&js, &f.alloc);
            lnv_strbuf_init(&check_sb, &f.alloc);

            /* 33-layer main tree (32 nested splits + leaf tabs = 33 layout nodes deep, JSON depth 35). */
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, "{\"version\":1,\"root\":"));
            for (k = 0u; k < 32u; ++k) {
                LNV_CHECK_OK(lnv_strbuf_append_cstr(&js,
                    "{\"type\":\"split\",\"vertical\":false,\"ratio\":0.5,\"first\":{\"type\":\"tabs\",\"panels\":[]},\"second\":"));
            }
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, "{\"type\":\"tabs\",\"panels\":[\"d0\"]}"));
            for (k = 0u; k < 32u; ++k) LNV_CHECK_OK(lnv_strbuf_append_char(&js, '}'));
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, ",\"floating\":[]}"));
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len),
                             LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
            LNV_CHECK(saved1.len == check_sb.len &&
                      memcmp(lnv_strbuf_cstr(&saved1), lnv_strbuf_cstr(&check_sb), saved1.len) == 0);

            /* 33-layer floating subtree (JSON depth 37 > DOM cap 36) rejected & rolls back. */
            lnv_strbuf_clear(&js);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js,
                "{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":200,\"h\":150,\"root\":"));
            for (k = 0u; k < 32u; ++k) {
                LNV_CHECK_OK(lnv_strbuf_append_cstr(&js,
                    "{\"type\":\"split\",\"vertical\":false,\"ratio\":0.5,\"first\":{\"type\":\"tabs\",\"panels\":[]},\"second\":"));
            }
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, "{\"type\":\"tabs\",\"panels\":[\"d0\"]}"));
            for (k = 0u; k < 32u; ++k) LNV_CHECK_OK(lnv_strbuf_append_char(&js, '}'));
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, "}]}"));
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len),
                             LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
            LNV_CHECK(saved1.len == check_sb.len &&
                      memcmp(lnv_strbuf_cstr(&saved1), lnv_strbuf_cstr(&check_sb), saved1.len) == 0);

            /* Legal 32-layer floating subtree (31 nested splits + leaf tabs = 32 deep, JSON depth 36) succeeds
             * when referencing an unknown panel on a no-host UI (or restoring a registered panel with host). */
            lnv_strbuf_clear(&js);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js,
                "{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":200,\"h\":150,\"root\":"));
            for (k = 0u; k < 31u; ++k) {
                LNV_CHECK_OK(lnv_strbuf_append_cstr(&js,
                    "{\"type\":\"split\",\"vertical\":false,\"ratio\":0.5,\"first\":{\"type\":\"tabs\",\"panels\":[]},\"second\":"));
            }
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, "{\"type\":\"tabs\",\"panels\":[\"ghost_d0\"]}"));
            for (k = 0u; k < 31u; ++k) LNV_CHECK_OK(lnv_strbuf_append_char(&js, '}'));
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&js, "}]}"));
            LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len));
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

            lnv_strbuf_destroy(&js);
            lnv_strbuf_destroy(&check_sb);
        }

        lnv_strbuf_destroy(&saved1);
        lnv_strbuf_destroy(&saved2);
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void test_pro_dock_space_layout_json_preserves_default_center_group(void)
{
    ProFx_ f;
    LnvNode dock, pa, pb, pc, pd;
    LnvDockPanelDesc d;
    LnvStrBuf saved, check_sb;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pc) == LNV_OK);

    /* Create editor A first (default center), then split sidebar B to the LEFT of A. */
    d = lnv_dock_panel_desc_default();
    d.panel_id = "editor_a"; d.content = pa;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d.panel_id = "sidebar_b"; d.content = pb;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor_a", LNV_DOCK_DROP_LEFT, 0.25f));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);

    /* Save and reload layout. */
    lnv_strbuf_init(&saved, &f.alloc);
    lnv_strbuf_init(&check_sb, &f.alloc);
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved));
    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved), saved.len));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

    /* Behavioral check: adding panel_c with anchor==NULL MUST dock into editor_a's group (hiding
     * editor_a while leaving sidebar_b visible), NOT into the leftmost sidebar_b group! */
    d = lnv_dock_panel_desc_default();
    d.panel_id = "panel_c"; d.content = pc;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
    LNV_CHECK((lnv_ui_get_node_(f.ui, pc)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
    LNV_CHECK((lnv_ui_get_node_(f.ui, pa)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);
    LNV_CHECK((lnv_ui_get_node_(f.ui, pb)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);

    /* Omitted registered panel also falls back into preserved default_center (editor_a), not sidebar_b. */
    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved), saved.len));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
    LNV_CHECK((lnv_ui_get_node_(f.ui, pa)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
    LNV_CHECK((lnv_ui_get_node_(f.ui, pc)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);
    LNV_CHECK((lnv_ui_get_node_(f.ui, pb)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "panel_c"));

    /* Legacy v1 JSON without "default_center" (or unknown panel ID) deterministically falls back
     * to leftmost leaf (sidebar_b). */
    {
        const char *legacy_js =
            "{\"version\":1,\"active\":\"editor_a\",\"default_center\":\"missing_id\","
            "\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.25,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"sidebar_b\"],\"active\":0},"
            "\"second\":{\"type\":\"tabs\",\"panels\":[\"editor_a\"],\"active\":0}},\"floating\":[]}";
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, legacy_js, strlen(legacy_js)));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pd) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "panel_d"; d.content = pd;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK((lnv_ui_get_node_(f.ui, pb)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);
        LNV_CHECK((lnv_ui_get_node_(f.ui, pa)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
        LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "panel_d"));
    }

    /* Malformed / duplicate default_center keys rejected atomically. */
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved));
    {
        static const char *const bad_dc[] = {
            "{\"version\":1,\"default_center\":\"\",\"root\":null}",
            "{\"version\":1,\"default_center\":\"a\\u0000b\",\"root\":null}",
            "{\"version\":1,\"default_center\":123,\"root\":null}",
            "{\"version\":1,\"default_center\":\"editor_a\",\"default_cent\\u0065r\":\"sidebar_b\",\"root\":null}",
        };
        size_t i;
        for (i = 0u; i < sizeof(bad_dc) / sizeof(bad_dc[0]); ++i) {
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, bad_dc[i], strlen(bad_dc[i])),
                             LNV_ERR_INVALID_DATA);
            LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
            LNV_CHECK(saved.len == check_sb.len &&
                      memcmp(lnv_strbuf_cstr(&saved), lnv_strbuf_cstr(&check_sb), saved.len) == 0);
        }
    }

    lnv_strbuf_destroy(&saved);
    lnv_strbuf_destroy(&check_sb);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== T5-UI-07 Step 3 Part 2: DockSpace floating / redock / rollback / reentrancy ============ */

typedef struct DockFloatHostMock_ {
    LnvUi *ui;
    LnvNode dock;
    uint64_t next_id;
    int create_calls;
    int destroy_calls;
    int live_windows;
    LnvViewportId last_vp;
    LnvViewportId last_ime_vp;
    bool last_ime_enabled;
    int ime_calls;
    LnvResult fail_create_with;
    int fail_create_countdown; /* >0: decrement per create; fail when hitting 1 (0 = disabled) */
    int reentrant_mode; /* 0=none, 1=remove panel, 2=destroy dock, 3=load_layout during create, 4=dock during destroy,
                         * 5=other_dock float on 1st create, 6=destroy earlier root node on 2nd create */
    LnvNode reentrant_other_dock;
    LnvNode reentrant_destroy_node;
    int reentrant_countdown;
    char reentrant_target[32];
    LnvRect last_create_hint;
} DockFloatHostMock_;

static LnvResult dfh_create_(void *user, const char *title_utf8, LnvRect placement_hint_dip,
                             LnvViewportId viewport, uint64_t *out_host_win_id)
{
    DockFloatHostMock_ *h = (DockFloatHostMock_ *)user;
    LNV_UNUSED(title_utf8);
    h->last_create_hint = placement_hint_dip;
    h->create_calls++;
    if (h->fail_create_countdown > 0) {
        if (h->fail_create_countdown == 1) {
            h->fail_create_countdown = 0;
            return (h->fail_create_with != LNV_OK) ? h->fail_create_with : LNV_ERR_UNSUPPORTED;
        }
        h->fail_create_countdown--;
    } else if (h->fail_create_with != LNV_OK) {
        return h->fail_create_with;
    }
    if (h->reentrant_mode == 1) {
        h->reentrant_mode = 0;
        (void)lnv_dock_space_remove_panel(h->ui, h->dock, h->reentrant_target);
    } else if (h->reentrant_mode == 2) {
        h->reentrant_mode = 0;
        lnv_node_destroy(h->ui, h->dock);
    } else if (h->reentrant_mode == 3) {
        const char *js = "{\"version\":1,\"active\":null,\"root\":null,\"floating\":[]}";
        h->reentrant_mode = 0;
        (void)lnv_dock_space_load_layout(h->ui, h->dock, js, strlen(js));
    } else if (h->reentrant_mode == 5) {
        h->reentrant_mode = 0;
        (void)lnv_dock_space_float_panel(h->ui, h->reentrant_other_dock, h->reentrant_target,
                                         lnv_rect(10.0f, 10.0f, 160.0f, 120.0f));
    } else if (h->reentrant_mode == 6) {
        if (h->reentrant_countdown <= 1) {
            h->reentrant_mode = 0;
            lnv_node_destroy(h->ui, h->reentrant_destroy_node);
        } else {
            h->reentrant_countdown--;
        }
    }
    h->next_id++;
    h->live_windows++;
    h->last_vp = viewport;
    *out_host_win_id = h->next_id;
    return LNV_OK;
}

static void dfh_destroy_(void *user, uint64_t host_win_id)
{
    DockFloatHostMock_ *h = (DockFloatHostMock_ *)user;
    LNV_UNUSED(host_win_id);
    h->destroy_calls++;
    h->live_windows--;
    if (h->reentrant_mode == 4) {
        h->reentrant_mode = 0;
        (void)lnv_dock_space_activate_panel(h->ui, h->dock, h->reentrant_target);
    }
}

static LnvResult dfh_ime_(void *user, LnvViewportId viewport, bool enabled, LnvRect caret_dip)
{
    DockFloatHostMock_ *h = (DockFloatHostMock_ *)user;
    LNV_UNUSED(caret_dip);
    h->ime_calls++;
    h->last_ime_vp = viewport;
    h->last_ime_enabled = enabled;
    return LNV_OK;
}

static void dfh_step_(ProFx_ *f, float w, float h, uint64_t t_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = (int64_t)(t_ms * 1000000ull);
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void test_pro_dock_space_floating_lifecycle_and_rollback(void)
{
    /* 1. Without a floating-capable host, float_panel returns UNSUPPORTED and keeps panel docked. */
    {
        ProFx_ f;
        LnvNode dock = {0u}, p1 = {0u};
        LnvDockPanelDesc d;
        bool is_fl = true;
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "ed"; d.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "ed", lnv_rect(0, 0, 320, 240)), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "ed", &is_fl));
        LNV_CHECK(!is_fl);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* 2. With floating host: float, redock, host rejection, OOM, reentrancy, close-to-redock,
     *    Ctrl+Tab across floating, save/load, 32-floating cap, and dock/ui destroy cleanup. */
    {
        ProFx_ f;
        DockFloatHostMock_ hm;
        LnvUiHostServices host;
        LnvNode dock = {0u}, p1 = {0u}, p2 = {0u}, p3 = {0u}, tf = {0u};
        LnvDockPanelDesc d;
        LnvStrBuf js;
        bool is_fl = false;
        LnvEvent ev;
        char act[64];
        size_t act_len = 0u;

        memset(&hm, 0, sizeof(hm));
        memset(&host, 0, sizeof(host));
        host.size = (uint32_t)sizeof(host);
        host.user = &hm;
        host.create_floating_window = dfh_create_;
        host.destroy_floating_window = dfh_destroy_;
        host.set_text_input_viewport = dfh_ime_;
        LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
        hm.ui = f.ui;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
        hm.dock = dock;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, p2, tf) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p3) == LNV_OK);

        d = lnv_dock_panel_desc_default();
        d.panel_id = "editor"; d.title_utf8 = "Editor"; d.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d = lnv_dock_panel_desc_default();
        d.panel_id = "inspector"; d.title_utf8 = "Inspector"; d.content = p2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_RIGHT, 0.35f));
        d = lnv_dock_panel_desc_default();
        d.panel_id = "pinned"; d.title_utf8 = "Pinned"; d.content = p3; d.floatable = false;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_CENTER, 0.5f));

        /* Non-floatable panel & allowFloating=false rejected with PRECONDITION. */
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "pinned", lnv_rect(10, 10, 300, 200)), LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, dock, LNV_PROP_ALLOW_FLOATING, false));
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(10, 10, 300, 200)), LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, dock, LNV_PROP_ALLOW_FLOATING, true));

        /* Invalid args (NaN / negative size / unknown id). */
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(NAN, 0, 200, 200)), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(0, 0, -10, 200)), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "no_such", lnv_rect(0, 0, 200, 200)), LNV_ERR_NOT_FOUND);

        /* Host rejection (UNSUPPORTED & OOM) rolls back atomically; panel stays docked. */
        hm.fail_create_with = LNV_ERR_UNSUPPORTED;
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(40, 40, 340, 220)), LNV_ERR_UNSUPPORTED);
        hm.fail_create_with = LNV_ERR_OUT_OF_MEMORY;
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(40, 40, 340, 220)), LNV_ERR_OUT_OF_MEMORY);
        hm.fail_create_with = LNV_OK;
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

        /* Float "inspector" cleanly -> active viewport switches, IME routes to secondary viewport. */
        LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(60, 80, 360, 240)));
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
        LNV_CHECK(is_fl);
        LNV_CHECK_EQ_INT(hm.live_windows, 1);
        LNV_CHECK(lnv_ui_active_viewport(f.ui) == hm.last_vp && hm.last_vp != LNV_VIEWPORT_MAIN);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        dfh_step_(&f, 800.0f, 600.0f, 0);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
        LNV_CHECK(hm.ime_calls > 0 && hm.last_ime_vp == hm.last_vp && hm.last_ime_enabled);

        /* Cannot dock another panel using a floating panel as anchor. */
        LNV_CHECK_EQ_INT(lnv_dock_space_dock_panel(f.ui, dock, "editor", "inspector", LNV_DOCK_DROP_LEFT, 0.5f),
                         LNV_ERR_INVALID_ARGUMENT);

        /* Ctrl+Tab in LINEAR mode cycles across docked panels AND floating panels. */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, dock, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "editor"));
        LNV_CHECK(lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.u.key.key = LNV_KEY_TAB;
        ev.u.key.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev)); /* editor -> pinned */
        dfh_step_(&f, 800.0f, 600.0f, 16);
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev)); /* pinned -> inspector (floating!) */
        dfh_step_(&f, 800.0f, 600.0f, 32);
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, act, sizeof(act), &act_len));
        LNV_CHECK(strcmp(act, "inspector") == 0);
        LNV_CHECK(lnv_ui_active_viewport(f.ui) == hm.last_vp);

        /* save_layout serializes floating panel entry; invalid load_layout keeps it floating. */
        lnv_strbuf_init(&js, lnv_default_allocator());
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"floating\":[{\"x\":60") != NULL);
        LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"inspector\"") != NULL);
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, "{bad", 4u), LNV_ERR_INVALID_DATA);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
        LNV_CHECK(is_fl && hm.live_windows == 1);

        /* WINDOW_CLOSE_REQUESTED on secondary viewport re-docks panel and destroys floating window. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
        LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, hm.last_vp, &ev));
        dfh_step_(&f, 800.0f, 600.0f, 48);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK(lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

        /* Float again, then redock via dock_panel with re-entrant destroy_floating_window callback. */
        LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(10, 10, 320, 220)));
        LNV_CHECK_EQ_INT(hm.live_windows, 1);
        hm.reentrant_mode = 4;
        snprintf(hm.reentrant_target, sizeof(hm.reentrant_target), "%s", "editor");
        LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "inspector", "editor", LNV_DOCK_DROP_BOTTOM, 0.4f));
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

        /* Re-entrant load_layout inside create_floating_window rolls back host window cleanly. */
        hm.reentrant_mode = 3;
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(10, 10, 300, 200)), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

        /* Re-entrant panel removal (destroys panel content) inside create_floating_window rolls back cleanly. */
        hm.reentrant_mode = 1;
        snprintf(hm.reentrant_target, sizeof(hm.reentrant_target), "%s", "inspector");
        LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(10, 10, 300, 200)), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

        /* Float ALL remaining floatable panels -> empty main tree allowed after removing pinned, then dock back! */
        LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "pinned"));
        LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "editor", lnv_rect(20, 20, 360, 240)));
        LNV_CHECK_EQ_INT(hm.live_windows, 1);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        /* Valid load_layout tears down floating viewport cleanly. */
        {
            const char *dock_all = "{\"version\":1,\"active\":\"editor\",\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"],\"active\":0},\"floating\":[]}";
            LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, dock_all, strlen(dock_all)));
            LNV_CHECK_EQ_INT(hm.live_windows, 0);
            LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "editor", &is_fl));
            LNV_CHECK(!is_fl);
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        }

        /* Enforce LNV_DOCK_MAX_FLOATING (32): 33rd float returns LIMIT_EXCEEDED; destroy UI cleans all 32! */
        {
            uint32_t k;
            for (k = 0u; k < LNV_DOCK_MAX_FLOATING; ++k) {
                char pid[32];
                LnvNode pn = {0u};
                snprintf(pid, sizeof(pid), "fl_%u", (unsigned)k);
                LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pn) == LNV_OK);
                d = lnv_dock_panel_desc_default();
                d.panel_id = pid; d.content = pn;
                LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
                LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, pid, lnv_rect(0, 0, 200, 150)));
            }
            LNV_CHECK_EQ_INT(hm.live_windows, (int)LNV_DOCK_MAX_FLOATING);
            LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "editor", lnv_rect(0, 0, 200, 150)), LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_EQ_INT(hm.live_windows, (int)LNV_DOCK_MAX_FLOATING);
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        }

        /* Re-entrant dock destroy inside create_floating_window on a fresh dock rolls back cleanly. */
        {
            LnvNode d2 = {0u}, q = {0u};
            /* Free 1 slot first so viewport_create reaches host callback. */
            LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "fl_0"));
            LNV_CHECK_EQ_INT(hm.live_windows, (int)LNV_DOCK_MAX_FLOATING - 1);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &d2) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), d2) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &q) == LNV_OK);
            d = lnv_dock_panel_desc_default();
            d.panel_id = "q"; d.content = q;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, d2, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
            hm.dock = d2;
            hm.reentrant_mode = 2;
            LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, d2, "q", lnv_rect(0, 0, 200, 150)), LNV_ERR_STALE_HANDLE);
            LNV_CHECK_EQ_INT(hm.live_windows, (int)LNV_DOCK_MAX_FLOATING - 1);
        }

        lnv_strbuf_destroy(&js);
        pro_fx_destroy_(&f); /* destroys all 31 remaining floating viewports via destroy_floating_window! */
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void test_pro_dock_space_floating_bounds_and_effective_size(void)
{
    ProFx_ f;
    DockFloatHostMock_ hm;
    LnvUiHostServices host;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u}, p3 = {0u};
    LnvDockPanelDesc d;
    LnvStrBuf js;
    LnvUiViewportMetrics vm;
    bool is_fl = false;

    memset(&hm, 0, sizeof(hm));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &hm;
    host.create_floating_window = dfh_create_;
    host.destroy_floating_window = dfh_destroy_;
    host.set_text_input_viewport = dfh_ime_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
    hm.ui = f.ui;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
    hm.dock = dock;
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p3) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "ed"; d.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d = lnv_dock_panel_desc_default();
    d.panel_id = "huge_min"; d.content = p2;
    d.min_width_dip = FLT_MAX; d.min_height_dip = 99999.0f;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "ed", LNV_DOCK_DROP_RIGHT, 0.4f));
    d = lnv_dock_panel_desc_default();
    d.panel_id = "small"; d.content = p3;
    d.min_width_dip = 0.0f; d.min_height_dip = 0.0f;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "ed", LNV_DOCK_DROP_BOTTOM, 0.4f));

    lnv_strbuf_init(&js, lnv_default_allocator());

    /* 1. Invalid bounds (NaN / Inf / negative) fail atomically without calling host. */
    LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "small", lnv_rect(INFINITY, 0.0f, 300.0f, 200.0f)),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "small", lnv_rect(0.0f, 0.0f, INFINITY, 200.0f)),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, dock, "small", lnv_rect(0.0f, 0.0f, 300.0f, -1.0f)),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(hm.create_calls, 0);
    LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "small", &is_fl));
    LNV_CHECK(!is_fl);

    /* 2. FLT_MAX & min_width_dip=FLT_MAX are clamped safely in float space to <= 16384 DIP. */
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "huge_min", lnv_rect(10.0f, 20.0f, FLT_MAX, 50000.0f)));
    LNV_CHECK(hm.last_create_hint.w >= 64.0f && hm.last_create_hint.w <= 16384.0f);
    LNV_CHECK(hm.last_create_hint.h >= 64.0f && hm.last_create_hint.h <= 16384.0f);
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "huge_min", "ed", LNV_DOCK_DROP_RIGHT, 0.4f));

    /* 3. Zero size uses default (320x240); sub-minimum (< 64) clamps to 64. */
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "small", lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)));
    LNV_CHECK(fabsf(hm.last_create_hint.w - 320.0f) < 0.5f && fabsf(hm.last_create_hint.h - 240.0f) < 0.5f);
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "small", "ed", LNV_DOCK_DROP_BOTTOM, 0.4f));

    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "small", lnv_rect(15.0f, 25.0f, 20.0f, 30.0f)));
    LNV_CHECK(fabsf(hm.last_create_hint.w - 64.0f) < 0.5f && fabsf(hm.last_create_hint.h - 64.0f) < 0.5f);

    /* 4. Host resize updates effective viewport metrics -> save_layout serializes resized dimensions. */
    vm = lnv_ui_viewport_metrics_default();
    vm.width = 512.0f;
    vm.height = 333.0f;
    vm.content_scale = 1.5f;
    LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, hm.last_vp, &vm));
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"w\":512,\"h\":333") != NULL);

    /* 5. Minimized viewport (0x0 metrics) preserves last non-zero dimensions in save_layout. */
    vm.width = 0.0f;
    vm.height = 0.0f;
    LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, hm.last_vp, &vm));
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"w\":512,\"h\":333") != NULL);

    /* 6. Restored to new size updates save_layout again. */
    vm.width = 640.0f;
    vm.height = 400.0f;
    LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, hm.last_vp, &vm));
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"w\":640,\"h\":400") != NULL);

    lnv_strbuf_destroy(&js);
    pro_fx_destroy_(&f);
    LNV_CHECK_EQ_INT(hm.live_windows, 0);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct DockLoadEvCounter_ {
    int layout_events;
    int active_events;
} DockLoadEvCounter_;

static void dfh_on_layout_ev_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DockLoadEvCounter_ *c = (DockLoadEvCounter_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    c->layout_events++;
}

static void dfh_on_active_ev_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DockLoadEvCounter_ *c = (DockLoadEvCounter_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    c->active_events++;
}

static void test_pro_dock_space_floating_load_layout_roundtrip_and_rollback(void)
{
    ProFx_ f;
    DockFloatHostMock_ hm;
    LnvUiHostServices host;
    DockLoadEvCounter_ evc;
    LnvNode dock = {0u}, p_ed = {0u}, p_ins = {0u}, p_con = {0u}, p_log = {0u}, p_pin = {0u};
    LnvDockPanelDesc d;
    LnvStrBuf saved_mixed, check_sb;
    bool is_fl = false;
    char act[64];

    memset(&hm, 0, sizeof(hm));
    memset(&host, 0, sizeof(host));
    memset(&evc, 0, sizeof(evc));
    host.size = (uint32_t)sizeof(host);
    host.user = &hm;
    host.create_floating_window = dfh_create_;
    host.destroy_floating_window = dfh_destroy_;
    host.set_text_input_viewport = dfh_ime_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
    hm.ui = f.ui;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
    hm.dock = dock;
    LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_LAYOUT_CHANGE, LNV_PHASE_BUBBLE,
                             dfh_on_layout_ev_, &evc, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, LNV_PHASE_BUBBLE,
                             dfh_on_active_ev_, &evc, NULL));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_ed) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_ins) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_con) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_log) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p_pin) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "editor"; d.content = p_ed;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d = lnv_dock_panel_desc_default();
    d.panel_id = "inspector"; d.content = p_ins;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_RIGHT, 0.35f));
    d = lnv_dock_panel_desc_default();
    d.panel_id = "console"; d.content = p_con;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_BOTTOM, 0.25f));
    d = lnv_dock_panel_desc_default();
    d.panel_id = "log"; d.content = p_log;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "console", LNV_DOCK_DROP_CENTER, 0.5f));
    d = lnv_dock_panel_desc_default();
    d.panel_id = "pinned"; d.content = p_pin; d.floatable = false;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "editor", LNV_DOCK_DROP_LEFT, 0.2f));

    lnv_strbuf_init(&saved_mixed, &f.alloc);
    lnv_strbuf_init(&check_sb, &f.alloc);

    /* 1. Float inspector & console (incl. negative multi-monitor x), update inspector virtual desktop
     *    position via LnvApp hook, save mixed docked+floating layout, verify effective coordinates serialized. */
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "inspector", lnv_rect(60.0f, 80.0f, 360.0f, 240.0f)));
    {
        LnvViewportId ins_vp = hm.last_vp;
        lnv_ui_viewport_set_position_(f.ui, ins_vp, -480.0f, 125.0f);
        dfh_step_(&f, 960.0f, 640.0f, 16u);
    }
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "console", lnv_rect(420.0f, 140.0f, 410.0f, 260.0f)));
    LNV_CHECK_EQ_INT(hm.live_windows, 2);

    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &saved_mixed));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&saved_mixed), "\"x\":-480,\"y\":125,\"w\":360,\"h\":240") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&saved_mixed), "\"x\":420,\"y\":140,\"w\":410,\"h\":260") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&saved_mixed), "\"active\":\"console\"") != NULL);

    /* 2. Re-dock everything, then restore mixed docked+floating layout via load_layout! */
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "inspector", NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "console", NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_EQ_INT(hm.live_windows, 0);

    evc.layout_events = 0;
    evc.active_events = 0;
    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved_mixed), saved_mixed.len));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
    LNV_CHECK_EQ_INT(hm.live_windows, 2);
    LNV_CHECK_EQ_INT(evc.layout_events, 1);
    LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "inspector", &is_fl));
    LNV_CHECK(is_fl);
    LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "console", &is_fl));
    LNV_CHECK(is_fl);
    LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "editor", &is_fl));
    LNV_CHECK(!is_fl);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, act, sizeof(act), NULL));
    LNV_CHECK(strcmp(act, "console") == 0);
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
    LNV_CHECK(saved_mixed.len == check_sb.len &&
              memcmp(lnv_strbuf_cstr(&saved_mixed), lnv_strbuf_cstr(&check_sb), saved_mixed.len) == 0);

    /* 3. Reloading identical mixed layout reuses existing floating windows (0 extra create/destroy calls);
     *    changing an already-floating panel's geometry stages a replacement window and rolls back cleanly on host error. */
    {
        int prev_creates = hm.create_calls;
        int prev_destroys = hm.destroy_calls;
        const char *moved_ins_js =
            "{\"version\":1,\"active\":\"console\","
            "\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\",\"log\",\"pinned\"],\"active\":0},"
            "\"floating\":[{\"x\":220,\"y\":160,\"w\":480,\"h\":320,\"root\":{\"type\":\"tabs\",\"panels\":[\"inspector\"]}},"
            "{\"x\":420,\"y\":140,\"w\":410,\"h\":260,\"root\":{\"type\":\"tabs\",\"panels\":[\"console\"]}}]}";
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved_mixed), saved_mixed.len));
        LNV_CHECK_EQ_INT(hm.create_calls, prev_creates);
        LNV_CHECK_EQ_INT(hm.destroy_calls, prev_destroys);
        LNV_CHECK_EQ_INT(hm.live_windows, 2);

        /* Host rejects replacement window -> inspector stays floating at old (-480, 125, 360, 240). */
        hm.fail_create_with = LNV_ERR_IO;
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, moved_ins_js, strlen(moved_ins_js)), LNV_ERR_IO);
        hm.fail_create_with = LNV_OK;
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
        LNV_CHECK(saved_mixed.len == check_sb.len &&
                  memcmp(lnv_strbuf_cstr(&saved_mixed), lnv_strbuf_cstr(&check_sb), saved_mixed.len) == 0);

        /* Host accepts -> only inspector is recreated (console reused!), live_windows stays 2. */
        prev_creates = hm.create_calls;
        prev_destroys = hm.destroy_calls;
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, moved_ins_js, strlen(moved_ins_js)));
        LNV_CHECK_EQ_INT(hm.create_calls, prev_creates + 1);
        LNV_CHECK_EQ_INT(hm.destroy_calls, prev_destroys + 1);
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&check_sb), "\"x\":220,\"y\":160,\"w\":480,\"h\":320") != NULL);

        /* Restore saved_mixed for subsequent checks. */
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved_mixed), saved_mixed.len));
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
    }

    /* 4. Geometry range validation + multi-panel floating entry rejection + non-floatable precondition:
     *    all must fail cleanly with atomic rollback (live_windows stays 2, layout byte-identical). */
    {
        static const struct {
            const char *json;
            LnvResult expected;
        } bad_float_cases[] = {
            {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":100000,\"y\":0,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}}]}", LNV_ERR_INVALID_DATA},
            {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":-40000,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}}]}", LNV_ERR_INVALID_DATA},
            {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":20000,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}}]}", LNV_ERR_INVALID_DATA},
            {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":300,\"h\":20000,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}}]}", LNV_ERR_INVALID_DATA},
            {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\",\"log\"]}}]}", LNV_ERR_UNSUPPORTED},
            {"{\"version\":1,\"root\":null,\"floating\":[{\"x\":0,\"y\":0,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"pinned\"]}}]}", LNV_ERR_PRECONDITION},
        };
        size_t bi;
        for (bi = 0u; bi < sizeof(bad_float_cases) / sizeof(bad_float_cases[0]); ++bi) {
            int prev_ev = evc.layout_events;
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, bad_float_cases[bi].json,
                                                        strlen(bad_float_cases[bi].json)),
                             bad_float_cases[bi].expected);
            LNV_CHECK_EQ_INT(hm.live_windows, 2);
            LNV_CHECK_EQ_INT(evc.layout_events, prev_ev);
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
            LNV_CHECK(saved_mixed.len == check_sb.len &&
                      memcmp(lnv_strbuf_cstr(&saved_mixed), lnv_strbuf_cstr(&check_sb), saved_mixed.len) == 0);
        }
    }

    /* 5. Host rejection on 2nd of 2 new floating windows rolls back 1st staged window atomically. */
    {
        const char *swap_js =
            "{\"version\":1,\"active\":\"log\",\"root\":{\"type\":\"tabs\",\"panels\":[\"inspector\",\"console\",\"pinned\"],\"active\":0},"
            "\"floating\":[{\"x\":10,\"y\":20,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}},"
            "{\"x\":40,\"y\":50,\"w\":320,\"h\":210,\"root\":{\"type\":\"tabs\",\"panels\":[\"log\"]}}]}";
        int prev_ev = evc.layout_events;
        hm.fail_create_with = LNV_ERR_UNSUPPORTED;
        hm.fail_create_countdown = 2; /* 1st (editor) succeeds, 2nd (log) rejected -> roll back editor! */
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, swap_js, strlen(swap_js)), LNV_ERR_UNSUPPORTED);
        hm.fail_create_with = LNV_OK;
        hm.fail_create_countdown = 0;
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
        LNV_CHECK_EQ_INT(evc.layout_events, prev_ev);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
        LNV_CHECK(saved_mixed.len == check_sb.len &&
                  memcmp(lnv_strbuf_cstr(&saved_mixed), lnv_strbuf_cstr(&check_sb), saved_mixed.len) == 0);

        /* 6. Re-entrant load_layout, remove_panel, and dock destroy inside create_floating_window
         *    all abort staged windows cleanly without leaks or UAF. */
        hm.reentrant_mode = 3;
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, swap_js, strlen(swap_js)), LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_EQ_INT(hm.live_windows, 0); /* inner re-entrant load docked all; outer staged window aborted */

        /* Re-entrant remove_panel on a fresh dock during load_layout create_floating_window. */
        {
            LnvNode dock_r = {0u}, r1 = {0u}, r2 = {0u};
            LnvNode saved_dock = hm.dock;
            const char *fl_r2 =
                "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"r1\"]},"
                "\"floating\":[{\"x\":10,\"y\":10,\"w\":200,\"h\":160,\"root\":{\"type\":\"tabs\",\"panels\":[\"r2\"]}}]}";
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock_r) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock_r) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &r1) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &r2) == LNV_OK);
            d = lnv_dock_panel_desc_default();
            d.panel_id = "r1"; d.content = r1;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock_r, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
            d.panel_id = "r2"; d.content = r2;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock_r, &d, "r1", LNV_DOCK_DROP_RIGHT, 0.5f));

            hm.dock = dock_r;
            hm.reentrant_mode = 1;
            memcpy(hm.reentrant_target, "r2", 3u);
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock_r, fl_r2, strlen(fl_r2)), LNV_ERR_STALE_HANDLE);
            LNV_CHECK_EQ_INT(hm.live_windows, 0);
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock_r));

            /* Re-entrant dock destroy during load_layout create_floating_window. */
            hm.reentrant_mode = 2;
            {
                const char *fl_r1 =
                    "{\"version\":1,\"root\":null,"
                    "\"floating\":[{\"x\":10,\"y\":10,\"w\":200,\"h\":160,\"root\":{\"type\":\"tabs\",\"panels\":[\"r1\"]}}]}";
                LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock_r, fl_r1, strlen(fl_r1)), LNV_ERR_STALE_HANDLE);
            }
            LNV_CHECK_EQ_INT(hm.live_windows, 0);
            hm.dock = saved_dock;
        }

        /* Restore mixed layout cleanly, then test re-entrant destroy_floating_window during retirement. */
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved_mixed), saved_mixed.len));
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
        hm.reentrant_mode = 4;
        memcpy(hm.reentrant_target, "editor", 7u);
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, swap_js, strlen(swap_js)));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "editor", &is_fl));
        LNV_CHECK(is_fl);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "log", &is_fl));
        LNV_CHECK(is_fl);
    }

    /* 7. OOM sweep during mixed floating load_layout: every OOM leaves layout & live_windows intact. */
    {
        int k;
        LnvStrBuf pre_oom;
        lnv_strbuf_init(&pre_oom, &f.alloc);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &pre_oom));
        for (k = 0; k < 48; ++k) {
            LnvResult lr;
            f.stats.fail_after = k;
            lr = lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&saved_mixed), saved_mixed.len);
            f.stats.fail_after = -1;
            LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
            if (lr == LNV_ERR_OUT_OF_MEMORY) {
                LNV_CHECK_EQ_INT(hm.live_windows, 2);
                LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
                LNV_CHECK(pre_oom.len == check_sb.len &&
                          memcmp(lnv_strbuf_cstr(&pre_oom), lnv_strbuf_cstr(&check_sb), pre_oom.len) == 0);
            } else {
                LNV_CHECK_OK(lr);
                LNV_CHECK_EQ_INT(hm.live_windows, 2);
                break;
            }
        }
        lnv_strbuf_destroy(&pre_oom);
    }

    /* 8. Viewport cap exceeded when another DockSpace already occupies secondary viewports. */
    {
        LnvNode dock2 = {0u};
        uint32_t fi;
        const char *need_three_js =
            "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"pinned\"]},"
            "\"floating\":[{\"x\":10,\"y\":10,\"w\":200,\"h\":160,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}},"
            "{\"x\":20,\"y\":20,\"w\":200,\"h\":160,\"root\":{\"type\":\"tabs\",\"panels\":[\"log\"]}},"
            "{\"x\":30,\"y\":30,\"w\":200,\"h\":160,\"root\":{\"type\":\"tabs\",\"panels\":[\"inspector\"]}}]}";
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock2) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock2) == LNV_OK);
        for (fi = 0u; fi < 30u; ++fi) {
            LnvNode cp = {0u};
            char pid[32];
            snprintf(pid, sizeof(pid), "other_%u", (unsigned)fi);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &cp) == LNV_OK);
            d = lnv_dock_panel_desc_default();
            d.panel_id = pid; d.content = cp;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock2, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
            LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock2, pid, lnv_rect(10.0f, 10.0f, 160.0f, 120.0f)));
        }
        /* Live viewports: 2 retiring (dock) + 30 (dock2) = 32. Requesting 3 floating windows exceeds cap 32! */
        LNV_CHECK_EQ_INT(hm.live_windows, 32);
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, need_three_js, strlen(need_three_js)),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(hm.live_windows, 32);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &check_sb));
        LNV_CHECK(saved_mixed.len == check_sb.len &&
                  memcmp(lnv_strbuf_cstr(&saved_mixed), lnv_strbuf_cstr(&check_sb), saved_mixed.len) == 0);
        lnv_node_destroy(f.ui, dock2);
        LNV_CHECK_EQ_INT(hm.live_windows, 2);
    }

    lnv_strbuf_destroy(&saved_mixed);
    lnv_strbuf_destroy(&check_sb);
    pro_fx_destroy_(&f);
    LNV_CHECK_EQ_INT(hm.live_windows, 0);
    LNV_CHECK(f.stats.live_allocs == 0);

    /* 9. No-host UI rejects floating restoration of registered panels with LNV_ERR_UNSUPPORTED,
     *    while still ignoring floating entries that reference only unknown panel IDs. */
    {
        ProFx_ nf;
        LnvNode ndock = {0u}, np = {0u};
        const char *reg_fl =
            "{\"version\":1,\"root\":null,\"floating\":[{\"x\":10,\"y\":20,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"]}}]}";
        const char *ghost_fl =
            "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a\"]},\"floating\":[{\"x\":10,\"y\":20,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"ghost\"]}}]}";
        LNV_REQUIRE(pro_fx_init_host_text_(&nf, NULL, false));
        LNV_REQUIRE(lnv_node_create(nf.ui, LNV_WIDGET_DOCK_SPACE, &ndock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(nf.ui, lnv_ui_root(nf.ui), ndock) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(nf.ui, LNV_WIDGET_PANEL, &np) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "a"; d.content = np;
        LNV_CHECK_OK(lnv_dock_space_add_panel(nf.ui, ndock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(nf.ui, ndock, reg_fl, strlen(reg_fl)), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_dock_space_load_layout(nf.ui, ndock, ghost_fl, strlen(ghost_fl)));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(nf.ui, ndock));
        pro_fx_destroy_(&nf);
        LNV_CHECK(nf.stats.live_allocs == 0);
    }
}

/* Failing-first regressions for PR #318 review (KI-184):
 * 1. Cross-DockSpace re-entrant viewport creation exhausting cap during a multi-window load_layout batch.
 * 2. Later create_floating_window callback destroying an earlier staged candidate root in the same batch.
 * 3. Same-frame stale queued WINDOW_MOVED ordering & minimized sentinel protection.
 * 4. Save->load self-compatibility for ultrawide 5120 DIP, oversized 20000 DIP, tiny 24 DIP, and minimized 0x0. */
static void test_pro_dock_space_floating_load_reentrant_cap_units_and_ultrawide(void)
{
    /* Part 1: Cross-DockSpace re-entrant viewport cap exhaustion (30 live on dockB; dockA loads 2;
     * inside dockA's 1st create callback, dockB floats a 31st panel -> dockA's state_gen unchanged). */
    {
        ProFx_ f;
        DockFloatHostMock_ hm;
        LnvUiHostServices host;
        LnvNode dockA = {0u}, dockB = {0u}, a1 = {0u}, a2 = {0u}, a3 = {0u};
        LnvDockPanelDesc d;
        LnvStrBuf before_a, after_a;
        uint32_t i;
        const char *load_two_a =
            "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a3\"]},"
            "\"floating\":[{\"x\":10,\"y\":10,\"w\":240,\"h\":180,\"root\":{\"type\":\"tabs\",\"panels\":[\"a1\"]}},"
            "{\"x\":40,\"y\":40,\"w\":240,\"h\":180,\"root\":{\"type\":\"tabs\",\"panels\":[\"a2\"]}}]}";

        memset(&hm, 0, sizeof(hm));
        memset(&host, 0, sizeof(host));
        host.size = (uint32_t)sizeof(host);
        host.user = &hm;
        host.create_floating_window = dfh_create_;
        host.destroy_floating_window = dfh_destroy_;
        LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
        hm.ui = f.ui;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dockA) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dockA) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dockB) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dockB) == LNV_OK);
        hm.dock = dockA;
        hm.reentrant_other_dock = dockB;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a2) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a3) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "a1"; d.content = a1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "a2"; d.content = a2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, "a1", LNV_DOCK_DROP_RIGHT, 0.5f));
        d.panel_id = "a3"; d.content = a3;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, "a2", LNV_DOCK_DROP_BOTTOM, 0.5f));

        /* Occupy 30 floating viewports on dockB + register 31st panel "b30" docked on dockB. */
        for (i = 0u; i < 31u; ++i) {
            LnvNode bp = {0u};
            char pid[32];
            snprintf(pid, sizeof(pid), "b%u", (unsigned)i);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &bp) == LNV_OK);
            d = lnv_dock_panel_desc_default();
            d.panel_id = pid; d.content = bp;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockB, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
            if (i < 30u) {
                LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dockB, pid, lnv_rect(10.0f, 10.0f, 160.0f, 120.0f)));
            }
        }
        LNV_CHECK_EQ_INT(hm.live_windows, 30);

        lnv_strbuf_init(&before_a, &f.alloc);
        lnv_strbuf_init(&after_a, &f.alloc);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dockA, &before_a));

        /* Inside dockA's 1st create_floating_window, dockB steals slot #31!
         * dockA MUST fail with LIMIT_EXCEEDED, abort its 1st staged host window, and keep dockA intact. */
        hm.reentrant_mode = 5;
        memcpy(hm.reentrant_target, "b30", 4u);
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dockA, load_two_a, strlen(load_two_a)),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(hm.live_windows, 31); /* only dockB's 31 live windows; 0 leaked from dockA */
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dockA));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dockB));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dockA, &after_a));
        LNV_CHECK(before_a.len == after_a.len &&
                  memcmp(lnv_strbuf_cstr(&before_a), lnv_strbuf_cstr(&after_a), before_a.len) == 0);

        lnv_strbuf_destroy(&before_a);
        lnv_strbuf_destroy(&after_a);
        pro_fx_destroy_(&f);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Part 2: Later create_floating_window callback destroys an earlier staged candidate root directly
     * (without bumping DockSpace::state_gen) -> whole batch must abort cleanly with 0 leaked windows. */
    {
        ProFx_ f;
        DockFloatHostMock_ hm;
        LnvUiHostServices host;
        LnvNode dock = {0u}, p1 = {0u}, p2 = {0u}, p3 = {0u};
        LnvDockPanelDesc d;
        bool is_fl = true;
        const char *load_two =
            "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"p3\"]},"
            "\"floating\":[{\"x\":10,\"y\":10,\"w\":240,\"h\":180,\"root\":{\"type\":\"tabs\",\"panels\":[\"p1\"]}},"
            "{\"x\":40,\"y\":40,\"w\":240,\"h\":180,\"root\":{\"type\":\"tabs\",\"panels\":[\"p2\"]}}]}";

        memset(&hm, 0, sizeof(hm));
        memset(&host, 0, sizeof(host));
        host.size = (uint32_t)sizeof(host);
        host.user = &hm;
        host.create_floating_window = dfh_create_;
        host.destroy_floating_window = dfh_destroy_;
        LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
        hm.ui = f.ui;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
        hm.dock = dock;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p3) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "p1"; d.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "p2"; d.content = p2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "p1", LNV_DOCK_DROP_RIGHT, 0.5f));
        d.panel_id = "p3"; d.content = p3;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "p2", LNV_DOCK_DROP_BOTTOM, 0.5f));

        hm.reentrant_mode = 6;
        hm.reentrant_countdown = 2; /* destroy p1 on the 2nd create_floating_window call (p2) */
        hm.reentrant_destroy_node = p1;
        LNV_CHECK(lnv_dock_space_load_layout(f.ui, dock, load_two, strlen(load_two)) != LNV_OK);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "p2", &is_fl));
        LNV_CHECK(!is_fl);

        pro_fx_destroy_(&f);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Part 3 & 4: Same-frame stale WINDOW_MOVED ordering + minimized protection + ultrawide 5120 /
     * oversized 20000 / tiny 24 / minimized 0x0 save->load self-compatibility. */
    {
        ProFx_ f;
        DockFloatHostMock_ hm;
        LnvUiHostServices host;
        LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
        LnvDockPanelDesc d;
        LnvUiViewportMetrics vm;
        LnvStrBuf js, js2;
        LnvEvent ev;
        LnvViewportId vp;

        memset(&hm, 0, sizeof(hm));
        memset(&host, 0, sizeof(host));
        host.size = (uint32_t)sizeof(host);
        host.user = &hm;
        host.create_floating_window = dfh_create_;
        host.destroy_floating_window = dfh_destroy_;
        LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
        hm.ui = f.ui;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
        hm.dock = dock;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "ed"; d.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d = lnv_dock_panel_desc_default();
        d.panel_id = "wide"; d.content = p2;
        d.min_width_dip = 64.0f; d.min_height_dip = 64.0f;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "ed", LNV_DOCK_DROP_RIGHT, 0.4f));

        LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "wide", lnv_rect(80.0f, 90.0f, 400.0f, 300.0f)));
        vp = hm.last_vp;

        lnv_strbuf_init(&js, &f.alloc);
        lnv_strbuf_init(&js2, &f.alloc);

        /* Same-frame stale queued WINDOW_MOVED(100,100) must NOT overwrite fresher authoritative (-480,125). */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_MOVED;
        ev.u.window.x = 100;
        ev.u.window.y = 100;
        LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, vp, &ev));
        lnv_ui_viewport_set_position_(f.ui, vp, -480.0f, 125.0f);
        dfh_step_(&f, 960.0f, 640.0f, 16u);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"x\":-480,\"y\":125") != NULL);

        /* Ultrawide 5120x1440 DIP must save AND reload cleanly! */
        vm = lnv_ui_viewport_metrics_default();
        vm.width = 5120.0f;
        vm.height = 1440.0f;
        vm.content_scale = 1.5f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, vp, &vm));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"w\":5120,\"h\":1440") != NULL);
        LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dock, "wide", "ed", LNV_DOCK_DROP_RIGHT, 0.4f));
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js2));
        LNV_CHECK(js.len == js2.len && memcmp(lnv_strbuf_cstr(&js), lnv_strbuf_cstr(&js2), js.len) == 0);
        vp = hm.last_vp;

        /* Oversized 20000x1200 DIP must clamp on save so load_layout ALWAYS succeeds! */
        vm.width = 20000.0f;
        vm.height = 1200.0f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, vp, &vm));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len));
        vp = hm.last_vp;

        /* Tiny 24x28 DIP normalizes cleanly on save and reloads cleanly! */
        vm.width = 24.0f;
        vm.height = 28.0f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, vp, &vm));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len));
        vp = hm.last_vp;

        /* Minimized 0x0 metrics + sentinel WINDOW_MOVED(-32000,-32000) must preserve last valid size & pos! */
        vm.width = 640.0f;
        vm.height = 360.0f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, vp, &vm));
        lnv_ui_viewport_set_position_(f.ui, vp, -320.0f, 150.0f);
        vm.width = 0.0f;
        vm.height = 0.0f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, vp, &vm));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_MOVED;
        ev.u.window.x = -32000;
        ev.u.window.y = -32000;
        LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, vp, &ev));
        dfh_step_(&f, 960.0f, 640.0f, 32u);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"x\":-320,\"y\":150,\"w\":640,\"h\":360") != NULL);
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len));

        /* WINDOW_MOVED (DIP) on a non-minimized viewport must NOT overwrite authoritative virtual desktop pos! */
        vp = hm.last_vp;
        vm.width = 640.0f;
        vm.height = 360.0f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f.ui, vp, &vm));
        lnv_ui_viewport_set_position_(f.ui, vp, 2400.0f, 180.0f);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_MOVED;
        ev.u.window.x = 1200;
        ev.u.window.y = 90;
        LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, vp, &ev));
        dfh_step_(&f, 960.0f, 640.0f, 48u);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"x\":2400,\"y\":180") != NULL);

        lnv_strbuf_destroy(&js2);
        lnv_strbuf_destroy(&js);
        pro_fx_destroy_(&f);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Part 5 (KI-403): Exact-fit retiring-slot reload succeeds (30 other + 2 retiring -> 2 new = 32/32);
     * short-by-one (29 other + 2 retiring -> 3 new while other dock steals 1) returns LIMIT_EXCEEDED
     * with original layout, active panel, and host window count completely preserved. */
    {
        ProFx_ f;
        DockFloatHostMock_ hm;
        LnvUiHostServices host;
        LnvNode dockA = {0u}, dockB = {0u};
        LnvNode a1 = {0u}, a2 = {0u}, a3 = {0u}, a4 = {0u};
        LnvDockPanelDesc d;
        LnvStrBuf before_a, after_a;
        char active_buf[64];
        size_t active_len = 0u;
        uint32_t i;
        const char *reload_two_moved =
            "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a3\",\"a4\"]},"
            "\"floating\":[{\"x\":2200,\"y\":120,\"w\":260,\"h\":190,\"root\":{\"type\":\"tabs\",\"panels\":[\"a1\"]}},"
            "{\"x\":2520,\"y\":160,\"w\":260,\"h\":190,\"root\":{\"type\":\"tabs\",\"panels\":[\"a2\"]}}]}";
        const char *reload_three_moved =
            "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"a4\"]},"
            "\"floating\":[{\"x\":2210,\"y\":125,\"w\":260,\"h\":190,\"root\":{\"type\":\"tabs\",\"panels\":[\"a1\"]}},"
            "{\"x\":2530,\"y\":165,\"w\":260,\"h\":190,\"root\":{\"type\":\"tabs\",\"panels\":[\"a2\"]}},"
            "{\"x\":2850,\"y\":205,\"w\":260,\"h\":190,\"root\":{\"type\":\"tabs\",\"panels\":[\"a3\"]}}]}";

        memset(&hm, 0, sizeof(hm));
        memset(&host, 0, sizeof(host));
        host.size = (uint32_t)sizeof(host);
        host.user = &hm;
        host.create_floating_window = dfh_create_;
        host.destroy_floating_window = dfh_destroy_;
        LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
        hm.ui = f.ui;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dockA) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dockA) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dockB) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dockB) == LNV_OK);
        hm.dock = dockA;
        hm.reentrant_other_dock = dockB;

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a2) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a3) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &a4) == LNV_OK);
        d = lnv_dock_panel_desc_default();
        d.panel_id = "a1"; d.content = a1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        d.panel_id = "a2"; d.content = a2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, "a1", LNV_DOCK_DROP_RIGHT, 0.5f));
        d.panel_id = "a3"; d.content = a3;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, "a2", LNV_DOCK_DROP_BOTTOM, 0.5f));
        d.panel_id = "a4"; d.content = a4;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockA, &d, "a3", LNV_DOCK_DROP_CENTER, 0.5f));

        /* dockA floats 2 panels; dockB floats 30 panels -> 32/32 full! */
        LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dockA, "a1", lnv_rect(10.0f, 10.0f, 240.0f, 180.0f)));
        LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dockA, "a2", lnv_rect(40.0f, 40.0f, 240.0f, 180.0f)));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dockA, "a1"));
        for (i = 0u; i < 30u; ++i) {
            LnvNode bp = {0u};
            char pid[32];
            snprintf(pid, sizeof(pid), "b%u", (unsigned)i);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &bp) == LNV_OK);
            d = lnv_dock_panel_desc_default();
            d.panel_id = pid; d.content = bp;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dockB, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
            LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dockB, pid, lnv_rect(10.0f, 10.0f, 160.0f, 120.0f)));
        }
        LNV_CHECK_EQ_INT(hm.live_windows, 32);

        /* 5a. Exact fit (30 other + 2 retiring -> 2 new = 32/32): MUST succeed and keep live_windows == 32! */
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dockA, reload_two_moved, strlen(reload_two_moved)));
        LNV_CHECK_EQ_INT(hm.live_windows, 32);
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dockA));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dockA, "a1"));

        lnv_strbuf_init(&before_a, &f.alloc);
        lnv_strbuf_init(&after_a, &f.alloc);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dockA, &before_a));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&before_a), "\"x\":2200,\"y\":120") != NULL);
        LNV_CHECK(strstr(lnv_strbuf_cstr(&before_a), "\"x\":2520,\"y\":160") != NULL);

        /* 5b. Short by one (30 other + 2 retiring -> 3 new = 33 > 32): MUST fail with LIMIT_EXCEEDED! */
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dockA, reload_three_moved, strlen(reload_three_moved)),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(hm.live_windows, 32);
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dockA, active_buf, sizeof(active_buf), &active_len));
        LNV_CHECK(strcmp(active_buf, "a1") == 0);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dockA, &after_a));
        LNV_CHECK(before_a.len == after_a.len &&
                  memcmp(lnv_strbuf_cstr(&before_a), lnv_strbuf_cstr(&after_a), before_a.len) == 0);

        /* 5c. Short by one dynamically mid-staging: dockA redocks a1/a2 (0 retiring), dockB redocks b29
         * (29 active -> 3 free slots); dockA starts loading 3 new candidates (needs 32 <= 32), and inside
         * the 1st callback dockB re-floats b29 -> dockA hits LIMIT_EXCEEDED, aborts staged candidates,
         * and preserves dockA layout, active panel, and exact host window count (30 on dockB, 0 on dockA)! */
        LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dockA, "a1", "a3", LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dockA, "a2", "a3", LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dockA, "a1"));
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dockA, &before_a));
        LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, dockB, "b29", NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_EQ_INT(hm.live_windows, 29);
        hm.reentrant_mode = 5;
        memcpy(hm.reentrant_target, "b29", 4u);
        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dockA, reload_three_moved, strlen(reload_three_moved)),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(hm.live_windows, 30); /* 30 on dockB + 0 on dockA; 0 staged leaks */
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dockA));
        LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dockB));
        LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dockA, active_buf, sizeof(active_buf), &active_len));
        LNV_CHECK(strcmp(active_buf, "a1") == 0);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dockA, &after_a));
        LNV_CHECK(before_a.len == after_a.len &&
                  memcmp(lnv_strbuf_cstr(&before_a), lnv_strbuf_cstr(&after_a), before_a.len) == 0);

        lnv_strbuf_destroy(&before_a);
        lnv_strbuf_destroy(&after_a);
        pro_fx_destroy_(&f);
        LNV_CHECK_EQ_INT(hm.live_windows, 0);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
}

static void t5_08_bind_text_cell_(LnvUi *ui, LnvNode cell_node, const LnvListModel *model,
                                  uint32_t row_index, uint32_t col_id, void *user)
{
    LNV_UNUSED(model);
    LNV_UNUSED(row_index);
    LNV_UNUSED(user);
    (void)lnv_node_set_string(ui, cell_node, LNV_PROP_TEXT, (col_id == 1u) ? "uilay_run" : "7340 B");
}

static void test_pro_t5_08_part3_ellipsis_alignment_rtl_and_dark_textarea(void)
{
    ProFx_ f;
    LnvNode tv, ta, pgrid, target, tr;
    LnvTableColumnDesc cols[2];
    LnvTableCellDelegate del;
    TestTable1MModel_ model;
    LnvRect cell_b;
    LnvNode first_cell;
    uint32_t rect_count = 0u;
    LnvRect text_rects[4];
    LnvEvent ev;
    LnvTheme *dark_th = NULL;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark_th) == LNV_OK);
    LNV_REQUIRE(lnv_ui_set_theme(f.ui, dark_th) == LNV_OK);
    lnv_theme_release(dark_th);

    /* 1. TextArea: default padding insets semantic text rects when explicit padding is zero. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(96.0f)));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "alpha\nbeta", 10u));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(ta), 0u, 5u, text_rects, 4u, &rect_count));
    LNV_CHECK(rect_count >= 1u);
    {
        LnvRect ta_b = lnv_ui_get_node_(f.ui, ta)->layout.bounds;
        LNV_CHECK(text_rects[0].x >= ta_b.x + 7.5f);
        LNV_CHECK(text_rects[0].y >= ta_b.y + 5.5f);
    }

    /* 2. TableView: Dark theme foreground inheritance, END-aligned cell stays inside column bounds
     * across frames, and RTL column placement + resize drag sign. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));

    cols[0] = lnv_table_column_desc_default();
    cols[0].column_id = 1u;
    cols[0].title_utf8 = "Symbol";
    cols[0].width_dip = 120.0f;
    cols[0].min_width_dip = 40.0f;
    cols[0].sortable = true;
    cols[0].resizable = true;
    cols[1] = lnv_table_column_desc_default();
    cols[1].column_id = 2u;
    cols[1].title_utf8 = "Size";
    cols[1].width_dip = 100.0f;
    cols[1].align = LNV_TEXT_ALIGN_END;
    cols[1].sortable = true;
    cols[1].resizable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 2u));

    del = lnv_table_cell_delegate_default();
    del.create_cell = t1m_create_cell_;
    del.bind_cell = t5_08_bind_text_cell_;
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tv, &del));

    memset(&model, 0, sizeof(model));
    model.base.vtbl = &t1m_vtbl_;
    model.count = 3u;
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &model.base));
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);
    /* Second frame verifies recycled pooled cells keep reconciled visibility & metrics. */
    rt_step_(f.ui, 40 * LNV_NS_PER_MS);

    /* LTR: first cell (row 0, col 0) is inset by 8dp and inherits bright Dark-theme foreground. */
    first_cell = lnv_node_first_child(f.ui, tv);
    LNV_REQUIRE(first_cell.id != 0u);
    {
        const LnvUiNode_ *cn0 = lnv_ui_get_node_(f.ui, first_cell);
        LnvNode second_cell = lnv_node_next_sibling(f.ui, first_cell);
        LnvRect tv_b = lnv_ui_get_node_(f.ui, tv)->layout.bounds;
        LNV_REQUIRE(cn0 != NULL && second_cell.id != 0u);
        LNV_CHECK(cn0->inherit_cache.foreground.r > 180u);
        cell_b = cn0->layout.bounds;
        LNV_CHECK(fabsf((cell_b.x - tv_b.x) - 8.0f) < 1.0f);
        /* END-aligned col 1 cell [tv_b.x + 120 .. tv_b.x + 220] must stay strictly within column. */
        {
            LnvRect c2_b = lnv_ui_get_node_(f.ui, second_cell)->layout.bounds;
            LNV_CHECK(c2_b.w > 8.0f);
            LNV_CHECK(c2_b.x >= tv_b.x + 120.0f + 7.5f);
            LNV_CHECK(c2_b.x + c2_b.w <= tv_b.x + 220.0f - 7.5f);
        }
    }

    /* Switch to RTL: col 0 moves to right side [tv_b.x + 300 - 120, tv_b.x + 300],
     * inherits direction==2u, and END-aligned col 1 stays inside [tv_b.x + 80, tv_b.x + 180]. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_DIRECTION, 2u));
    rt_step_(f.ui, 48 * LNV_NS_PER_MS);
    first_cell = lnv_node_first_child(f.ui, tv);
    LNV_REQUIRE(first_cell.id != 0u);
    {
        const LnvUiNode_ *cn0 = lnv_ui_get_node_(f.ui, first_cell);
        LnvNode second_cell = lnv_node_next_sibling(f.ui, first_cell);
        LnvRect tv_b = lnv_ui_get_node_(f.ui, tv)->layout.bounds;
        LNV_REQUIRE(cn0 != NULL && second_cell.id != 0u);
        LNV_CHECK_EQ_U64(cn0->layout_cache.direction, 2u);
        cell_b = cn0->layout.bounds;
        LNV_CHECK(cell_b.x >= tv_b.x + 180.0f + 7.5f);
        LNV_CHECK(cell_b.x + cell_b.w <= tv_b.x + 300.0f - 7.5f);
        {
            LnvRect c2_b = lnv_ui_get_node_(f.ui, second_cell)->layout.bounds;
            LNV_CHECK(c2_b.x >= tv_b.x + 80.0f + 7.5f);
            LNV_CHECK(c2_b.x + c2_b.w <= tv_b.x + 180.0f - 7.5f);
        }

        /* RTL resize drag: col 0's trailing (left) edge is at tv_b.x + 180; dragging left by 20dp widens it to 140dp,
         * shifting col 1's right edge left by 20dp to tv_b.x + 160. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = tv_b.x + 180.0f;
        ev.u.pointer.y = tv_b.y + 12.0f;
        (void)lnv_ui_push_event(f.ui, &ev);
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.x = tv_b.x + 160.0f;
        (void)lnv_ui_push_event(f.ui, &ev);
        ev.type = LNV_EVENT_POINTER_UP;
        (void)lnv_ui_push_event(f.ui, &ev);
        rt_step_(f.ui, 64 * LNV_NS_PER_MS);

        second_cell = lnv_node_next_sibling(f.ui, lnv_node_first_child(f.ui, tv));
        LNV_REQUIRE(second_cell.id != 0u);
        {
            LnvRect c2_b = lnv_ui_get_node_(f.ui, second_cell)->layout.bounds;
            LNV_CHECK(c2_b.x >= tv_b.x + 60.0f + 7.5f);
            LNV_CHECK(c2_b.x + c2_b.w <= tv_b.x + 160.0f - 7.5f);
        }
    }

    /* 2b. TreeView: LNV_PROP_INDENT property registration must work without invalid-argument error. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tr) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tr) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tr, LNV_PROP_INDENT, 14.0f));

    /* 3. PropertyGrid: single-line ellipsis on narrow name column + RTL value/name flip. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &target) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pgrid) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, pgrid) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pgrid, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pgrid, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    {
        LnvPropertySource *src = NULL;
        LnvTextLayoutDesc ld;
        LnvTextStyle ts;
        LnvTextLayout *tl = NULL;
        LnvTextMetrics tm;
        LNV_CHECK_OK(lnv_property_source_from_ui_node(f.ui, target, &src));
        LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pgrid, src));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, pgrid, LNV_PROP_DIRECTION, 2u));
        rt_step_(f.ui, 80 * LNV_NS_PER_MS);

        /* Verify single-line ellipsis layout flags produce truncated=true for long property names. */
        memset(&ts, 0, sizeof(ts));
        ts.font.family = "LnvTestSans";
        ts.font.weight = 400u;
        ts.size = 13.0f;
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = f.fc;
        ld.text = "minimumDockSplitRatioThreshold";
        ld.text_len = strlen(ld.text);
        ld.styles = &ts;
        ld.style_count = 1u;
        ld.max_width = 70.0f;
        ld.max_lines = 1u;
        ld.wrap = LNV_TEXT_WRAP_NONE;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        LNV_CHECK_OK(lnv_text_layout_create(f.te, &ld, &tl));
        memset(&tm, 0, sizeof(tm));
        lnv_text_layout_metrics(tl, &tm);
        LNV_CHECK(tm.truncated);
        lnv_text_layout_destroy(tl);

        LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pgrid, NULL));
        lnv_property_source_destroy(src);
    }
    lnv_node_destroy(f.ui, target);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== TableView & TreeView Bind/Create Callback Re-entrancy Safety (KI-179) ================== */

typedef struct ReentTblModel_ {
    LnvListModel base;
    uint32_t count;
} ReentTblModel_;

static uint32_t reent_tbl_count_(const LnvListModel *m) { return ((const ReentTblModel_ *)m)->count; }
static uint64_t reent_tbl_key_(const LnvListModel *m, uint32_t idx)
{
    LNV_UNUSED(m);
    return (uint64_t)idx + 1ull;
}

static const LnvListModelVtbl g_reent_tbl_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), reent_tbl_count_, reent_tbl_key_, NULL, NULL, NULL, NULL
};

typedef struct ReentTblCtx_ {
    LnvNode tv;
    int mode; /* 1=clear columns in bind, 2=clear model in bind, 3=destroy tv in create */
    uint32_t calls;
} ReentTblCtx_;

static LnvResult reent_tbl_create_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out_cell)
{
    ReentTblCtx_ *c = (ReentTblCtx_ *)user;
    LNV_UNUSED(col_id);
    c->calls++;
    if (c->mode == 3 && c->calls == 1u) {
        LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, out_cell);
        lnv_node_destroy(ui, c->tv);
        return r;
    }
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_cell);
}

static void reent_tbl_bind_(LnvUi *ui, LnvNode cell, const LnvListModel *model, uint32_t row, uint32_t col_id,
                            void *user)
{
    ReentTblCtx_ *c = (ReentTblCtx_ *)user;
    LNV_UNUSED(cell);
    LNV_UNUSED(model);
    LNV_UNUSED(row);
    LNV_UNUSED(col_id);
    c->calls++;
    if (c->mode == 1 && c->calls == 2u) {
        (void)lnv_table_view_set_columns(ui, c->tv, NULL, 0u);
    } else if (c->mode == 2 && c->calls == 2u) {
        (void)lnv_table_view_set_model(ui, c->tv, NULL);
    }
}

typedef struct ReentTreeModel_ {
    LnvTreeModel base;
    LnvUi *ui;
    LnvNode tree;
    int vt_mode; /* 1=clear model inside item_view_type */
    uint32_t vt_calls;
} ReentTreeModel_;

static uint32_t reent_tree_cc_(const LnvTreeModel *m, uint64_t pid)
{
    LNV_UNUSED(m);
    return pid == 0ull ? 4u : 0u;
}

static uint64_t reent_tree_cid_(const LnvTreeModel *m, uint64_t pid, uint32_t idx)
{
    LNV_UNUSED(m);
    return pid == 0ull ? (uint64_t)(idx + 1u) : 0ull;
}

static uint32_t reent_tree_vt_(const LnvTreeModel *m, uint64_t nid)
{
    ReentTreeModel_ *tm = (ReentTreeModel_ *)(uintptr_t)m;
    LNV_UNUSED(nid);
    tm->vt_calls++;
    if (tm->vt_mode == 1 && tm->vt_calls == 1u) {
        (void)lnv_tree_view_set_model(tm->ui, tm->tree, NULL);
    }
    return 0u;
}

static const LnvTreeModelVtbl g_reent_tree_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl), reent_tree_cc_, reent_tree_cid_, NULL, reent_tree_vt_, NULL, NULL
};

typedef struct ReentTreeCtx_ {
    LnvNode tree;
    int mode; /* 1=clear model in bind, 2=destroy tree in create */
    uint32_t calls;
} ReentTreeCtx_;

static LnvResult reent_tree_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out_item)
{
    ReentTreeCtx_ *c = (ReentTreeCtx_ *)user;
    LNV_UNUSED(vt);
    c->calls++;
    if (c->mode == 2 && c->calls == 1u) {
        LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, out_item);
        lnv_node_destroy(ui, c->tree);
        return r;
    }
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_item);
}

static void reent_tree_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *model, uint64_t nid, uint32_t depth,
                             bool expanded, bool has_children, void *user)
{
    ReentTreeCtx_ *c = (ReentTreeCtx_ *)user;
    LNV_UNUSED(item);
    LNV_UNUSED(model);
    LNV_UNUSED(nid);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    c->calls++;
    if (c->mode == 1 && c->calls == 2u) {
        (void)lnv_tree_view_set_model(ui, c->tree, NULL);
    }
}

static void test_pro_table_and_tree_bind_reentrancy_and_destroy(void)
{
    ProFx_ f;
    int m;
    LNV_REQUIRE(pro_fx_init_(&f));

    /* TableView: mode 1 (clear columns in bind_cell), mode 2 (clear model), mode 3 (destroy in create_cell). */
    for (m = 1; m <= 3; ++m) {
        LnvNode tv = {0u};
        LnvTableColumnDesc cols[2];
        LnvTableCellDelegate del = lnv_table_cell_delegate_default();
        ReentTblModel_ tm;
        ReentTblCtx_ rctx;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        cols[0] = lnv_table_column_desc_default();
        cols[0].column_id = 1u;
        cols[0].title_utf8 = "A";
        cols[0].width_dip = 90.0f;
        cols[1] = lnv_table_column_desc_default();
        cols[1].column_id = 2u;
        cols[1].title_utf8 = "B";
        cols[1].width_dip = 90.0f;
        LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 2u));
        tm.base.vtbl = &g_reent_tbl_vtbl_;
        tm.count = 4u;
        memset(&rctx, 0, sizeof(rctx));
        rctx.tv = tv;
        rctx.mode = m;
        del.user = &rctx;
        del.create_cell = reent_tbl_create_;
        del.bind_cell = reent_tbl_bind_;
        LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tv, &del));
        LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &tm.base));
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
        rt_step_(f.ui, (int64_t)(m * 16) * LNV_NS_PER_MS);
        LNV_CHECK(rctx.calls >= 1u);
        if (m == 3) {
            LNV_CHECK(!lnv_node_is_valid(f.ui, tv));
        } else {
            LNV_CHECK(lnv_node_is_valid(f.ui, tv));
            (void)lnv_table_view_set_model(f.ui, tv, NULL);
            lnv_node_destroy(f.ui, tv);
        }
    }

    /* TreeView: item_view_type clears model, bind_item clears model, create_item destroys tree. */
    for (m = 0; m <= 2; ++m) {
        LnvNode tr = {0u};
        LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
        ReentTreeModel_ tm;
        ReentTreeCtx_ rctx;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tr) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tr, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tr, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        memset(&tm, 0, sizeof(tm));
        tm.base.vtbl = &g_reent_tree_vtbl_;
        tm.ui = f.ui;
        tm.tree = tr;
        tm.vt_mode = (m == 0) ? 1 : 0;
        memset(&rctx, 0, sizeof(rctx));
        rctx.tree = tr;
        rctx.mode = m;
        del.user = &rctx;
        del.create_item = reent_tree_create_;
        del.bind_item = reent_tree_bind_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tr, &del));
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tr, &tm.base));
        LNV_REQUIRE(lnv_node_append(f.ui, f.root, tr) == LNV_OK);
        rt_step_(f.ui, (int64_t)((m + 4) * 16) * LNV_NS_PER_MS);
        if (m == 2) {
            LNV_CHECK(!lnv_node_is_valid(f.ui, tr));
        } else {
            LNV_CHECK(lnv_node_is_valid(f.ui, tr));
            (void)lnv_tree_view_set_model(f.ui, tr, NULL);
            lnv_node_destroy(f.ui, tr);
        }
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== PropertyGrid Hover Full-Name Tooltip & Description Area Hit Bounds (KI-179) ============ */

typedef struct PgDescHitSrc_ {
    LnvPropertySource base;
    bool hidden_toggle;
    uint32_t set_calls;
} PgDescHitSrc_;

static uint32_t pg_dh_count_(const LnvPropertySource *src)
{
    LNV_UNUSED(src);
    return 6u;
}

static LnvResult pg_dh_describe_(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out)
{
    static const char *const k_names[6] = {
        "minimumDockSplitRatioThreshold", "alpha", "beta", "gamma", "delta", "obscuredBoolBehindDesc"
    };
    LNV_UNUSED(src);
    if (out == NULL || index >= 6u) return LNV_ERR_INVALID_ARGUMENT;
    *out = lnv_property_entry_default();
    out->id = index + 1u;
    out->group_utf8 = "General";
    out->name_utf8 = k_names[index];
    out->display_name_utf8 = k_names[index];
    out->description_utf8 = "Test description.";
    out->type = (index == 5u) ? LNV_VALUE_BOOL : LNV_VALUE_FLOAT;
    return LNV_OK;
}

static LnvResult pg_dh_get_(const LnvPropertySource *src, uint32_t id, LnvValue *out)
{
    const PgDescHitSrc_ *s = (const PgDescHitSrc_ *)src;
    memset(out, 0, sizeof(*out));
    if (id == 6u) {
        out->type = LNV_VALUE_BOOL;
        out->u.b = s->hidden_toggle;
        return LNV_OK;
    }
    out->type = LNV_VALUE_FLOAT;
    out->u.f = 1.0f;
    return LNV_OK;
}

static LnvResult pg_dh_set_(LnvPropertySource *src, uint32_t id, const LnvValue *val)
{
    PgDescHitSrc_ *s = (PgDescHitSrc_ *)src;
    s->set_calls++;
    if (id == 6u && val != NULL && val->type == LNV_VALUE_BOOL) {
        s->hidden_toggle = val->u.b;
        return LNV_OK;
    }
    return LNV_ERR_INVALID_ARGUMENT;
}

static const LnvPropertySourceVtbl g_pg_dh_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl), pg_dh_count_, pg_dh_describe_, pg_dh_get_, pg_dh_set_
};

static void test_pro_property_grid_hover_full_name_and_desc_hit_bounds(void)
{
    ProFx_ f;
    LnvNode pg = {0u};
    PgDescHitSrc_ src;
    LnvEvent ev;
    LnvRect wb;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.root, LNV_PROP_FONT_FAMILY, "LnvTestSans"));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 24.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, 0.50f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, true));
    memset(&src, 0, sizeof(src));
    src.base.vtbl = &g_pg_dh_vtbl_;
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &src.base));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, pg) == LNV_OK);
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    wb = lnv_node_window_bounds(f.ui, pg);

    /* Rows: 0=Group(0..24), 1=minimumDockSplitRatioThreshold(24..48), ..., 6=obscuredBoolBehindDesc(144..168).
       With h=180 and desc_h=46, list_h=134: row 6 (y=144..168) lies completely BEHIND the description footer! */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = wb.x + 80.0f;
    ev.u.pointer.y = wb.y + 152.0f; /* inside description footer (134..180), over obscured row 6! */
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);
    /* Clicking in the description area MUST NOT activate or toggle row 6! */
    LNV_CHECK_EQ_U64(src.set_calls, 0u);
    LNV_CHECK(!src.hidden_toggle);

    /* Hovering over row 1 (long name minimumDockSplitRatioThreshold) at 150 DIP width:
       tooltip layout must show the FULL name (not truncated, wrapped across >= 2 lines). */
    {
        int32_t hrow = -1;
        bool name_trunc = false, tip_trunc = true;
        uint32_t tip_lines = 0u;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.x = wb.x + 30.0f;
        ev.u.pointer.y = wb.y + 34.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        rt_step_(f.ui, 48 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, &name_trunc, &tip_trunc, &tip_lines));
        LNV_CHECK_EQ_INT(hrow, 1);
        LNV_CHECK(name_trunc);
        LNV_CHECK(!tip_trunc);
        LNV_CHECK(tip_lines >= 1u);

        /* Narrow the panel to 96 DIP so even the full-width tooltip must wrap across >= 2 lines without truncating! */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(96.0f)));
        rt_step_(f.ui, 56 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, &name_trunc, &tip_trunc, &tip_lines));
        LNV_CHECK_EQ_INT(hrow, 1);
        LNV_CHECK(name_trunc);
        LNV_CHECK(!tip_trunc);
        LNV_CHECK(tip_lines >= 2u);

        /* Moving pointer into the description footer clears hovered_row (shared list bounds). */
        ev.u.pointer.y = wb.y + 152.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        rt_step_(f.ui, 64 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, NULL, NULL, NULL));
        LNV_CHECK_EQ_INT(hrow, -1);
    }

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    lnv_node_destroy(f.ui, pg);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct WpgFitSource_ {
    LnvPropertySource base;
    const char *name;
    const char *val_str;
} WpgFitSource_;

static uint32_t wpg_fit_count_(const LnvPropertySource *s) { (void)s; return 1u; }

static LnvResult wpg_fit_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    const WpgFitSource_ *fs = (const WpgFitSource_ *)s;
    if (idx >= 1u || out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out = lnv_property_entry_default();
    out->id = 1u;
    out->group_utf8 = "General";
    out->name_utf8 = fs->name;
    out->display_name_utf8 = fs->name;
    out->description_utf8 = "Auto-fit & drag test property.";
    out->type = LNV_VALUE_STRING;
    return LNV_OK;
}

static LnvResult wpg_fit_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const WpgFitSource_ *fs = (const WpgFitSource_ *)s;
    if (id != 1u || out == NULL) return LNV_ERR_NOT_FOUND;
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_STRING;
    out->u.str.ptr = fs->val_str;
    out->u.str.len = strlen(fs->val_str);
    return LNV_OK;
}

static LnvResult wpg_fit_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    (void)s; (void)id; (void)v;
    return LNV_OK;
}

static const LnvPropertySourceVtbl g_wpg_fit_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    wpg_fit_count_,
    wpg_fit_desc_,
    wpg_fit_get_,
    wpg_fit_set_,
};

static void test_pro_property_grid_auto_fit_and_user_drag(void)
{
    ProFx_ f;
    LnvNode pg = {0u};
    WpgFitSource_ short_src, long_src;
    LnvRect wb;
    LnvEvent ev;
    LnvValue rv;
    bool trunc_long = true, trunc_short = true;
    int32_t hrow = -1;

    pro_fx_init_(&f);
    memset(&short_src, 0, sizeof(short_src));
    short_src.base.vtbl = &g_wpg_fit_vtbl_;
    short_src.name = "id";
    short_src.val_str = "value";

    memset(&long_src, 0, sizeof(long_src));
    long_src.base.vtbl = &g_wpg_fit_vtbl_;
    long_src.name = "accentColorHexValue";
    long_src.val_str = "#2F6FEBFF";

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 24.0f));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), pg));

    /* 1. Content-fitted initial width: long name ("accentColorHexValue") fits without truncation at 260 DIP! */
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &long_src.base));
    rt_step_(f.ui, 16 * LNV_NS_PER_MS);
    wb = lnv_node_window_bounds(f.ui, pg);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = wb.x + 24.0f;
    ev.u.pointer.y = wb.y + 34.0f; /* row 1: property row under "General" header */
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, &trunc_long, NULL, NULL));
    LNV_CHECK_EQ_INT(hrow, 1);
    LNV_CHECK(!trunc_long);

    /* 1b. Resizing PropertyGrid width MUST reuse cached max_name_w/max_val_w without re-measuring text. */
    {
        uint32_t runs_before = lnv_wpg_auto_measure_runs_for_test_(f.ui, pg);
        LNV_CHECK(runs_before >= 1u);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(220.0f)));
        rt_step_(f.ui, 34 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, NULL, NULL, NULL));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        rt_step_(f.ui, 36 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, NULL, NULL, NULL));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
        rt_step_(f.ui, 38 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, NULL, NULL, NULL));
        LNV_CHECK_EQ_U64(lnv_wpg_auto_measure_runs_for_test_(f.ui, pg), runs_before);
        wb = lnv_node_window_bounds(f.ui, pg);
    }

    /* 2. Dragging the column divider sets user ratio and preserves it across refresh & source swap! */
    {
        /* Find current auto split by probing a sweep of pointer moves or dragging from the computed divider.
         * At 260 DIP, "accentColorHexValue" needs ~150 DIP (ratio ~0.58). Probe in 2 DIP steps to locate divider. */
        float split_probe_x = -1.0f;
        float px;
        for (px = 78.0f; px <= 190.0f; px += 2.0f) {
            ev.type = LNV_EVENT_POINTER_MOVE;
            ev.u.pointer.x = wb.x + px;
            ev.u.pointer.y = wb.y + 34.0f;
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
            rt_step_(f.ui, 40 * LNV_NS_PER_MS);
            LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, NULL, NULL, NULL));
            if (hrow == -1) {
                /* hovered_row becomes -1 when pointer enters the divider hit zone! */
                split_probe_x = px;
                break;
            }
        }
        LNV_REQUIRE(split_probe_x > 100.0f && split_probe_x < 190.0f);

        /* Drag divider left to ~30% (x = 78 DIP) so long name truncates. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = wb.x + split_probe_x;
        ev.u.pointer.y = wb.y + 34.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        rt_step_(f.ui, 48 * LNV_NS_PER_MS);

        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.x = wb.x + 78.0f;
        ev.u.pointer.y = wb.y + 34.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        rt_step_(f.ui, 56 * LNV_NS_PER_MS);

        ev.type = LNV_EVENT_POINTER_UP;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = wb.x + 78.0f;
        ev.u.pointer.y = wb.y + 34.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        rt_step_(f.ui, 64 * LNV_NS_PER_MS);

        memset(&rv, 0, sizeof(rv));
        LNV_CHECK_OK(lnv_node_get(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, &rv));
        LNV_CHECK(rv.type == LNV_VALUE_FLOAT && fabsf(rv.u.f - (78.0f / 260.0f)) < 0.02f);

        /* Refresh and swap source: user-dragged ratio MUST persist (never reset back to auto-fit)! */
        LNV_CHECK_OK(lnv_property_grid_refresh(f.ui, pg));
        LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &short_src.base));
        rt_step_(f.ui, 72 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &long_src.base));
        rt_step_(f.ui, 80 * LNV_NS_PER_MS);

        memset(&rv, 0, sizeof(rv));
        LNV_CHECK_OK(lnv_node_get(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, &rv));
        LNV_CHECK(rv.type == LNV_VALUE_FLOAT && fabsf(rv.u.f - (78.0f / 260.0f)) < 0.02f);

        /* Because user narrowed the column to 78 DIP, long name is now truncated. */
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.x = wb.x + 24.0f;
        ev.u.pointer.y = wb.y + 34.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        rt_step_(f.ui, 88 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, &trunc_short, NULL, NULL));
        LNV_CHECK_EQ_INT(hrow, 1);
        LNV_CHECK(trunc_short);

        /* 3. Programmatic lnv_node_set_float after user drag MUST take effect (layout restore / reset). */
        LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, 0.70f));
        rt_step_(f.ui, 96 * LNV_NS_PER_MS);
        memset(&rv, 0, sizeof(rv));
        LNV_CHECK_OK(lnv_node_get(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, &rv));
        LNV_CHECK(rv.type == LNV_VALUE_FLOAT && fabsf(rv.u.f - 0.70f) < 0.005f);
        LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, pg, &hrow, &trunc_short, NULL, NULL));
        LNV_CHECK_EQ_INT(hrow, 1);
        LNV_CHECK(!trunc_short);
    }

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    lnv_node_destroy(f.ui, pg);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct FocusTreeModel_ {
    LnvTreeModel base;
    uint32_t count;
} FocusTreeModel_;

static uint32_t ft_child_count_(const LnvTreeModel *m, uint64_t parent_id)
{
    const FocusTreeModel_ *fm = (const FocusTreeModel_ *)m;
    return (parent_id == 0ull) ? fm->count : 0u;
}
static uint64_t ft_child_id_(const LnvTreeModel *m, uint64_t parent_id, uint32_t idx)
{
    (void)m;
    return (parent_id == 0ull) ? (uint64_t)(idx + 1u) : 0ull;
}
static bool ft_has_children_(const LnvTreeModel *m, uint64_t id)
{
    (void)m;
    return (id == 0ull);
}
static const LnvTreeModelVtbl g_ft_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl), ft_child_count_, ft_child_id_, ft_has_children_, NULL, NULL, NULL
};

typedef struct FocusListModel_ {
    LnvListModel base;
    uint32_t count;
    uint64_t key_offset;
} FocusListModel_;

static uint32_t fl_count_(const LnvListModel *m) { return ((const FocusListModel_ *)m)->count; }
static uint64_t fl_key_(const LnvListModel *m, uint32_t i)
{
    return ((const FocusListModel_ *)m)->key_offset + (uint64_t)(i + 1u);
}
static const LnvListModelVtbl g_fl_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), fl_count_, fl_key_, NULL, NULL, NULL, NULL
};

typedef struct FocusPropSource_ {
    LnvPropertySource base;
    uint32_t count;
} FocusPropSource_;

static uint32_t fp_count_(const LnvPropertySource *s) { return ((const FocusPropSource_ *)s)->count; }
static LnvResult fp_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    static const char *const k_names[16] = {
        "p00", "p01", "p02", "p03", "p04", "p05", "p06", "p07",
        "p08", "p09", "p10", "p11", "p12", "p13", "p14", "p15",
    };
    const FocusPropSource_ *fs = (const FocusPropSource_ *)s;
    if (idx >= fs->count || out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = "General";
    out->name_utf8 = k_names[idx & 15u];
    out->display_name_utf8 = k_names[idx & 15u];
    out->type = LNV_VALUE_INT32;
    return LNV_OK;
}
static LnvResult fp_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    (void)s;
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_INT32;
    out->u.i = (int32_t)id;
    return LNV_OK;
}
static LnvResult fp_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    (void)s; (void)id; (void)v;
    return LNV_OK;
}
static const LnvPropertySourceVtbl g_fp_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl), fp_count_, fp_desc_, fp_get_, fp_set_
};

static void focus_draw_frame_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvGpuTexture tex, LnvUi *ui, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    fi.width = 320.0f;
    fi.height = 160.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(24u, 28u, 36u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = t_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
}

/* PR #323 review #1: When FOCUS_VISIBLE is active on TreeView, TableView, or PropertyGrid and the
 * focused row is scrolled out of view (or deselected in TableView), the widget MUST fall back to
 * drawing its outer focus ring so keyboard focus never disappears. */
static void test_pro_focus_ring_fallback_scrolled_and_deselected(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode tv = {0u}, tbl = {0u}, pg = {0u};
    FocusTreeModel_ tm;
    FocusListModel_ lm;
    FocusPropSource_ ps;
    LnvTableColumnDesc col = lnv_table_column_desc_default();
    LnvValue sv;
    LnvResult gr;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    gr = lnv_gpu_device_create(ctx, &gdd, &dev);
    if (gr != LNV_OK) {
        gdd.flags = 0u;
        gr = lnv_gpu_device_create(ctx, &gdd, &dev);
    }
    if (gr != LNV_OK || dev == NULL) {
        lnv_context_destroy(ctx);
        return; /* no GPU backend available in this build */
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 320u;
    td.height = 160u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    /* 1. TreeView: selected row 1 visible -> row ring (1); scrolled off-screen -> outer ring (2). */
    tm.base.vtbl = &g_ft_vtbl_;
    tm.count = 16u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tv, LNV_PROP_ITEM_EXTENT, 24.0f));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_tree_view_select_node(ui, tv, 1ull, true));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tv));
    LNV_CHECK_OK(lnv_node_focus(ui, tv, LNV_FOCUS_TAB));

    focus_draw_frame_(dev, r2d, tex, ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wtv_last_focus_ring_mode_for_test_(ui, tv), 1);

    memset(&sv, 0, sizeof(sv));
    sv.type = LNV_VALUE_POINT;
    sv.u.vec2 = lnv_vec2(0.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, tv, LNV_PROP_SCROLL_OFFSET, &sv));
    focus_draw_frame_(dev, r2d, tex, ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wtv_last_focus_ring_mode_for_test_(ui, tv), 2);
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, NULL));
    lnv_node_destroy(ui, tv);

    /* 2. TableView: row 0 visible -> row ring (1); scrolled off-screen -> outer ring (2);
     *    primary_selected still valid (< row_count) but row 0 deselected (key changed / cleared) -> outer ring (2). */
    lm.base.vtbl = &g_fl_vtbl_;
    lm.count = 16u;
    lm.key_offset = 0ull;
    col.column_id = 1u;
    col.title_utf8 = "Col";
    col.width_dip = 100.0f;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &tbl) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tbl, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tbl, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tbl, LNV_PROP_ROW_HEIGHT, 24.0f));
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, tbl, &col, 1u));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, tbl, 0u, true));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tbl));
    LNV_CHECK_OK(lnv_node_focus(ui, tbl, LNV_FOCUS_TAB));

    focus_draw_frame_(dev, r2d, tex, ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wtb_last_focus_ring_mode_for_test_(ui, tbl), 1);

    sv.u.vec2 = lnv_vec2(0.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, tbl, LNV_PROP_SCROLL_OFFSET, &sv));
    focus_draw_frame_(dev, r2d, tex, ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wtb_last_focus_ring_mode_for_test_(ui, tbl), 2);

    sv.u.vec2 = lnv_vec2(0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(ui, tbl, LNV_PROP_SCROLL_OFFSET, &sv));
    /* Primary selected row remains valid index 0 (< row_count), but key changed so row 0 is no longer selected! */
    lm.key_offset = 100ull;
    focus_draw_frame_(dev, r2d, tex, ui, 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wtb_last_focus_ring_mode_for_test_(ui, tbl), 2);

    /* Explicit clear selection also draws outer focus ring. */
    LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, tbl, LNV_LIST_NO_INDEX, true));
    focus_draw_frame_(dev, r2d, tex, ui, 88 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wtb_last_focus_ring_mode_for_test_(ui, tbl), 2);
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tbl, NULL));
    lnv_node_destroy(ui, tbl);

    /* 3. PropertyGrid: row 1 selected & visible -> row ring (1); scrolled off-screen -> outer ring (2). */
    ps.base.vtbl = &g_fp_vtbl_;
    ps.count = 16u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, pg, LNV_PROP_ROW_HEIGHT, 24.0f));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, &ps.base));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), pg));
    LNV_CHECK_OK(lnv_node_focus(ui, pg, LNV_FOCUS_TAB));
    /* Move selection down to row 1 via key event so selected_row is active & visible. */
    {
        LnvEvent ke;
        memset(&ke, 0, sizeof(ke));
        ke.type = LNV_EVENT_KEY_DOWN;
        ke.u.key.key = LNV_KEY_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
    }
    focus_draw_frame_(dev, r2d, tex, ui, 96 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wpg_last_focus_ring_mode_for_test_(ui, pg), 1);

    sv.u.vec2 = lnv_vec2(0.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, pg, LNV_PROP_SCROLL_OFFSET, &sv));
    focus_draw_frame_(dev, r2d, tex, ui, 112 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT((int)lnv_wpg_last_focus_ring_mode_for_test_(ui, pg), 2);

    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, NULL));
    lnv_node_destroy(ui, pg);
    lnv_ui_destroy(ui);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ---- PR E regression tests (§0, 33#1, 33#7/39#1, 33#8/39#2, 33#9) -------------------------- */

static void test_pro_prE_text_area_max_lines_and_wrap_select_all(void)
{
    /* Part 1 (§0): 1,000,001 newlines must return LNV_ERR_LIMIT_EXCEEDED without uint32 wraparound. */
    {
        ProFx_ f;
        LnvNode ta = {0u};
        size_t big_len = (size_t)LNV_TEXT_AREA_MAX_LINES + 1u;
        char *big = (char *)malloc(big_len);
        LnvTextRange rng = {0u, 0u};
        LNV_REQUIRE(big != NULL);
        memset(big, '\n', big_len);
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
        LNV_CHECK_EQ_INT(lnv_text_area_set_text(f.ui, ta, big, big_len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "ab", 2u));
        rng.start_byte = 1u;
        rng.end_byte = 1u;
        LNV_CHECK_EQ_INT(lnv_text_area_replace_range(f.ui, ta, rng, big, big_len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
        free(big);
        lnv_node_destroy(f.ui, ta);
        pro_fx_destroy_(&f);
    }

    /* Part 2 (33#1): word-wrapped single line producing > 4 selection rects must not read OOB. */
    {
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvTextEngine *te = NULL;
        LnvFontCollection *fc = NULL;
        uint8_t *ttf = NULL;
        size_t ttf_size = 0u;
        LnvUi *ui = NULL;
        LnvGpuTexture tex = {0u};
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td;
        LnvFontSource fsrc;
        LnvFontCollectionDesc fcd;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvNode ta = {0u};
        LnvResult gr;
        const char *long_line =
            "WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW "
            "WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW "
            "WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW WWWWWWWWWW";
        LnvTextRange sel;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        gr = lnv_gpu_device_create(ctx, &gdd, &dev);
        if (gr != LNV_OK) {
            gdd.flags = 0u;
            gr = lnv_gpu_device_create(ctx, &gdd, &dev);
        }
        if (gr != LNV_OK || dev == NULL) {
            lnv_context_destroy(ctx);
            return;
        }
        LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
        LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
        ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
        LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
        memset(&fsrc, 0, sizeof(fsrc));
        memset(&fcd, 0, sizeof(fcd));
        fsrc.data = ttf;
        fsrc.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &fsrc;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 320u;
        td.height = 240u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

        ud.render2d = r2d;
        ud.text = te;
        ud.fonts = fc;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(ui, ta, LNV_PROP_WORD_WRAP, true));
        LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, long_line, strlen(long_line)));
        sel.start_byte = 0u;
        sel.end_byte = (uint32_t)strlen(long_line);
        LNV_CHECK_OK(lnv_text_area_set_selection(ui, ta, sel));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ta));

        /* Confirm the layout truly produces > 4 selection rectangles. */
        {
            LnvTextStyle st;
            LnvTextLayoutDesc ld;
            LnvTextLayout *lay = NULL;
            memset(&st, 0, sizeof(st));
            st.font.family = "LnvTestSans";
            st.font.weight = 400u;
            st.size = 14.0f;
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.text = long_line;
            ld.text_len = strlen(long_line);
            ld.fonts = fc;
            ld.styles = &st;
            ld.style_count = 1u;
            ld.max_width = 64.0f;
            ld.wrap = LNV_TEXT_WRAP_WORD;
            LNV_REQUIRE(lnv_text_layout_create(te, &ld, &lay) == LNV_OK);
            LNV_CHECK(lnv_text_layout_selection_rects(lay, 0u, strlen(long_line), NULL, 0u) > 4u);
            lnv_text_layout_destroy(lay);
        }

        focus_draw_frame_(dev, r2d, tex, ui, 16 * LNV_NS_PER_MS);
        lnv_node_destroy(ui, ta);
        lnv_ui_destroy(ui);
        lnv_gpu_texture_destroy(dev, tex);
        lnv_font_collection_release(fc);
        free(ttf);
        lnv_text_engine_destroy(te);
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

typedef struct PrEToastCtx_ {
    LnvUi *ui;
    LnvNode host;
    int mode; /* 0=destroy host, 1=clear host, 2=reentrant push */
    uint32_t fires;
} PrEToastCtx_;

static void prE_toast_close_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PrEToastCtx_ *c = (PrEToastCtx_ *)user;
    LNV_UNUSED(ev);
    c->fires++;
    if (c->mode == 0) {
        lnv_node_destroy(ui, c->host);
    } else if (c->mode == 1) {
        (void)lnv_toast_host_clear(ui, c->host);
    } else if (c->mode == 2 && c->fires == 1u) {
        uint32_t k;
        for (k = 0u; k < 10u; ++k) {
            LnvToastDesc d = lnv_toast_desc_default();
            d.message_utf8 = "reentrant";
            d.severity = LNV_TOAST_ERROR;
            d.duration_ms = 0u;
            (void)lnv_toast_host_push(ui, c->host, &d, NULL);
        }
    }
}

static void test_pro_prE_toast_close_reentrancy_and_eviction(void)
{
    /* Case 1: CLOSE destroys host during push eviction (max_visible = 1). */
    {
        ProFx_ f;
        PrEToastCtx_ tc = {0};
        LnvNode host = {0u};
        LnvToastDesc d = lnv_toast_desc_default();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &host) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, host, LNV_PROP_MAX_VISIBLE, 1));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        tc.ui = f.ui;
        tc.host = host;
        tc.mode = 0;
        LNV_CHECK_OK(lnv_node_on(f.ui, host, LNV_UI_EVENT_CLOSE, 0u, prE_toast_close_cb_, &tc, NULL));
        d.message_utf8 = "first";
        d.duration_ms = 0u;
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, NULL));
        d.message_utf8 = "second";
        LNV_CHECK_EQ_INT(lnv_toast_host_push(f.ui, host, &d, NULL), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_EQ_U64(tc.fires, 1u);
        LNV_CHECK(!lnv_node_is_valid(f.ui, host));
        pro_fx_destroy_(&f);
    }

    /* Case 2: CLOSE destroys host during dismiss. */
    {
        ProFx_ f;
        PrEToastCtx_ tc = {0};
        LnvNode host = {0u};
        uint64_t tid = 0u;
        LnvToastDesc d = lnv_toast_desc_default();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &host) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        tc.ui = f.ui;
        tc.host = host;
        tc.mode = 0;
        LNV_CHECK_OK(lnv_node_on(f.ui, host, LNV_UI_EVENT_CLOSE, 0u, prE_toast_close_cb_, &tc, NULL));
        d.message_utf8 = "bye";
        d.duration_ms = 1000u;
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, &tid));
        LNV_CHECK_OK(lnv_toast_host_dismiss(f.ui, host, tid));
        LNV_CHECK_EQ_U64(tc.fires, 1u);
        LNV_CHECK(!lnv_node_is_valid(f.ui, host));
        pro_fx_destroy_(&f);
    }

    /* Case 3: CLOSE clears host during TIMER expiration of multiple toasts. */
    {
        ProFx_ f;
        PrEToastCtx_ tc = {0};
        LnvNode host = {0u};
        LnvToastDesc d = lnv_toast_desc_default();
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &host) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        tc.ui = f.ui;
        tc.host = host;
        tc.mode = 1;
        LNV_CHECK_OK(lnv_node_on(f.ui, host, LNV_UI_EVENT_CLOSE, 0u, prE_toast_close_cb_, &tc, NULL));
        d.message_utf8 = "t1";
        d.duration_ms = 1u;
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, NULL));
        d.message_utf8 = "t2";
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, NULL));
        lnv_sleep_ns(20LL * LNV_NS_PER_MS);
        fi.width = 400.0f;
        fi.height = 300.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        /* Virtual clock starts on first frame after push (43#10); advance past 1ms duration. */
        fi.time_ns += 500000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK_EQ_U64(tc.fires, 1u);
        lnv_node_destroy(f.ui, host);
        pro_fx_destroy_(&f);
    }

    /* Case 4: CLOSE re-enters push filling beyond initial cap (8) during eviction. */
    {
        ProFx_ f;
        PrEToastCtx_ tc = {0};
        LnvNode host = {0u};
        LnvToastDesc d = lnv_toast_desc_default();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &host) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, host, LNV_PROP_MAX_VISIBLE, 1));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        tc.ui = f.ui;
        tc.host = host;
        tc.mode = 2;
        LNV_CHECK_OK(lnv_node_on(f.ui, host, LNV_UI_EVENT_CLOSE, 0u, prE_toast_close_cb_, &tc, NULL));
        d.message_utf8 = "seed";
        d.duration_ms = 0u;
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, NULL));
        d.message_utf8 = "trigger";
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, NULL));
        lnv_node_destroy(f.ui, host);
        pro_fx_destroy_(&f);
    }

    /* Case 5: CLOSE destroys host during POINTER_DOWN dismiss. */
    {
        ProFx_ f;
        PrEToastCtx_ tc = {0};
        LnvNode host = {0u};
        LnvToastDesc d = lnv_toast_desc_default();
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvEvent ev;
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &host) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, host, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, host, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        tc.ui = f.ui;
        tc.host = host;
        tc.mode = 0;
        LNV_CHECK_OK(lnv_node_on(f.ui, host, LNV_UI_EVENT_CLOSE, 0u, prE_toast_close_cb_, &tc, NULL));
        d.message_utf8 = "clickme";
        d.duration_ms = 0u;
        d.dismissible = true;
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, host, &d, NULL));
        fi.width = 400.0f;
        fi.height = 300.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 16000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = 200.0f;
        ev.u.pointer.y = 30.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        fi.time_ns = 32000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK_EQ_U64(tc.fires, 1u);
        LNV_CHECK(!lnv_node_is_valid(f.ui, host));
        pro_fx_destroy_(&f);
    }
}

typedef struct NoShrinkWrap_ {
    LnvTrackingAllocator ta;
    LnvAllocator iface;
    uint32_t shrink_rejected;
} NoShrinkWrap_;

static void *ns_alloc_(void *u, size_t sz, size_t al)
{
    NoShrinkWrap_ *w = (NoShrinkWrap_ *)u;
    return w->ta.iface.alloc(w->ta.iface.user, sz, al);
}
static void *ns_realloc_(void *u, void *p, size_t old_sz, size_t new_sz, size_t al)
{
    NoShrinkWrap_ *w = (NoShrinkWrap_ *)u;
    if (p != NULL && new_sz < old_sz) {
        w->shrink_rejected++;
        return NULL;
    }
    return w->ta.iface.realloc(w->ta.iface.user, p, old_sz, new_sz, al);
}
static void ns_free_(void *u, void *p, size_t sz, size_t al)
{
    NoShrinkWrap_ *w = (NoShrinkWrap_ *)u;
    w->ta.iface.free(w->ta.iface.user, p, sz, al);
}

typedef struct PrEPgSource_ {
    LnvPropertySource base;
    LnvUi *ui;
    LnvNode pg;
    uint32_t count;
    int destroy_in; /* 0=none, 1=count, 2=describe, 3=set_value */
    bool fired;
} PrEPgSource_;

static uint32_t prE_pg_count_(const LnvPropertySource *s)
{
    PrEPgSource_ *ps = (PrEPgSource_ *)(uintptr_t)s;
    if (ps->destroy_in == 1 && !ps->fired) {
        ps->fired = true;
        lnv_node_destroy(ps->ui, ps->pg);
    }
    return ps->count;
}
static LnvResult prE_pg_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    PrEPgSource_ *ps = (PrEPgSource_ *)(uintptr_t)s;
    static const char *const k_names[4] = {"a", "b", "c", "d"};
    if (ps->destroy_in == 2 && idx == 0u && !ps->fired) {
        ps->fired = true;
        lnv_node_destroy(ps->ui, ps->pg);
    }
    if (idx >= ps->count || out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = "Shared";
    out->name_utf8 = k_names[idx & 3u];
    out->display_name_utf8 = k_names[idx & 3u];
    out->type = LNV_VALUE_BOOL;
    return LNV_OK;
}
static LnvResult prE_pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    LNV_UNUSED(s); LNV_UNUSED(id);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_BOOL;
    out->u.b = false;
    return LNV_OK;
}
static LnvResult prE_pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    PrEPgSource_ *ps = (PrEPgSource_ *)s;
    LNV_UNUSED(id); LNV_UNUSED(v);
    if (ps->destroy_in == 3 && !ps->fired) {
        ps->fired = true;
        lnv_node_destroy(ps->ui, ps->pg);
    }
    return LNV_OK;
}
static const LnvPropertySourceVtbl g_prE_pg_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl), prE_pg_count_, prE_pg_desc_, prE_pg_get_, prE_pg_set_
};

typedef struct PrEPgFocusCtx_ {
    LnvNode pg;
    PrEPgSource_ *src;
    bool fired;
} PrEPgFocusCtx_;

static void prE_pg_focus_shrink_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PrEPgFocusCtx_ *fc = (PrEPgFocusCtx_ *)user;
    LNV_UNUSED(ev);
    if (!fc->fired) {
        fc->fired = true;
        fc->src->count = 1u;
        (void)lnv_property_grid_refresh(ui, fc->pg);
    }
}

static void prE_pg_prop_change_destroy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvNode *pg = (LnvNode *)user;
    LNV_UNUSED(ev);
    lnv_node_destroy(ui, *pg);
}

static void test_pro_prE_property_grid_reentrancy_and_no_shrink(void)
{
    /* Part 1 (33#8 / 39#2): no-shrink realloc under LnvTrackingAllocator (disable context track wrapper). */
    {
        NoShrinkWrap_ w;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode pg = {0u};
        PrEPgSource_ ps;
        LnvAllocStats st;

        memset(&w, 0, sizeof(w));
        LNV_REQUIRE(lnv_tracking_allocator_init(&w.ta, NULL) == LNV_OK);
        w.iface = lnv_allocator_init();
        w.iface.user = &w;
        w.iface.alloc = ns_alloc_;
        w.iface.realloc = ns_realloc_;
        w.iface.free = ns_free_;
        cd.allocator = &w.iface;
        cd.flags &= ~LNV_CONTEXT_TRACK_ALLOCATIONS;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

        memset(&ps, 0, sizeof(ps));
        ps.base.vtbl = &g_prE_pg_vtbl_;
        ps.ui = ui;
        ps.count = 4u; /* 4 entries, 1 shared group -> shrink 4 -> 1 rejected */
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
        ps.pg = pg;
        LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, &ps.base));
        LNV_CHECK(w.shrink_rejected > 0u);
        LNV_CHECK_OK(lnv_property_grid_refresh(ui, pg));
        lnv_node_destroy(ui, pg);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&w.ta, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&w.ta);
    }

    /* Part 2 (33#9): count/describe/set_value/PROPERTY_CHANGE destroy PropertyGrid at callback_depth == 0. */
    {
        int mode;
        for (mode = 1; mode <= 3; ++mode) {
            ProFx_ f;
            LnvNode pg = {0u};
            PrEPgSource_ ps;
            LnvValue bv;
            LNV_REQUIRE(pro_fx_init_(&f));
            memset(&ps, 0, sizeof(ps));
            ps.base.vtbl = &g_prE_pg_vtbl_;
            ps.ui = f.ui;
            ps.count = 4u;
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
            ps.pg = pg;
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, pg));
            if (mode == 3) {
                LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &ps.base));
                ps.destroy_in = 3;
                memset(&bv, 0, sizeof(bv));
                bv.type = LNV_VALUE_BOOL;
                bv.u.b = true;
                LNV_CHECK_OK(lnv_property_grid_set_value(f.ui, pg, 1u, &bv));
            } else {
                ps.destroy_in = mode;
                LNV_CHECK_EQ_INT(lnv_property_grid_set_source(f.ui, pg, &ps.base), LNV_ERR_STALE_HANDLE);
            }
            LNV_CHECK(ps.fired);
            LNV_CHECK(!lnv_node_is_valid(f.ui, pg));
            pro_fx_destroy_(&f);
        }
        {
            ProFx_ f;
            LnvNode pg = {0u};
            PrEPgSource_ ps;
            LnvValue bv;
            LNV_REQUIRE(pro_fx_init_(&f));
            memset(&ps, 0, sizeof(ps));
            ps.base.vtbl = &g_prE_pg_vtbl_;
            ps.ui = f.ui;
            ps.count = 2u;
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
            ps.pg = pg;
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, pg));
            LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &ps.base));
            LNV_CHECK_OK(lnv_node_on(f.ui, pg, LNV_UI_EVENT_PROPERTY_CHANGE, 0u,
                                     prE_pg_prop_change_destroy_cb_, &pg, NULL));
            memset(&bv, 0, sizeof(bv));
            bv.type = LNV_VALUE_BOOL;
            bv.u.b = true;
            LNV_CHECK_OK(lnv_property_grid_set_value(f.ui, pg, 1u, &bv));
            LNV_CHECK(!lnv_node_is_valid(f.ui, pg));
            pro_fx_destroy_(&f);
        }
    }

    /* Part 3 (33#9): FOCUS_GAINED shrinks source rows before activate_row_(row) runs. */
    {
        ProFx_ f;
        LnvNode pg = {0u};
        PrEPgSource_ ps;
        PrEPgFocusCtx_ fc;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvEvent ev;
        LNV_REQUIRE(pro_fx_init_(&f));
        memset(&ps, 0, sizeof(ps));
        ps.base.vtbl = &g_prE_pg_vtbl_;
        ps.ui = f.ui;
        ps.count = 8u;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
        ps.pg = pg;
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(320.0f)));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 24.0f));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
        LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &ps.base));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, pg));
        memset(&fc, 0, sizeof(fc));
        fc.pg = pg;
        fc.src = &ps;
        LNV_CHECK_OK(lnv_node_on(f.ui, pg, LNV_UI_EVENT_FOCUS_GAINED, 0u, prE_pg_focus_shrink_cb_, &fc, NULL));
        fi.width = 400.0f;
        fi.height = 400.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 16000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        /* Click row index 5 (y = 5 * 24 + 12 = 132). FOCUS_GAINED shrinks source to 1 property (2 rows). */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = 40.0f;
        ev.u.pointer.y = 132.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        fi.time_ns = 32000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK(fc.fired);
        lnv_node_destroy(f.ui, pg);
        pro_fx_destroy_(&f);
    }
}

/* PR C (34#2): restored floating window via load_layout must default to window_focused = true. */
static void test_pro_dock_space_prC_restored_float_window_focused(void)
{
    ProFx_ f;
    DockFloatHostMock_ hm;
    LnvUiHostServices host;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u}, tf = {0u};
    LnvDockPanelDesc d;
    const char *js =
        "{\"version\":1,\"active\":\"main\",\"root\":{\"type\":\"tabs\",\"panels\":[\"main\"],\"active\":0},"
        "\"floating\":[{\"x\":40,\"y\":40,\"w\":320,\"h\":220,"
        "\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"],\"active\":0}}]}";

    memset(&hm, 0, sizeof(hm));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &hm;
    host.create_floating_window = dfh_create_;
    host.destroy_floating_window = dfh_destroy_;
    host.set_text_input_viewport = dfh_ime_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
    hm.ui = f.ui;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
    hm.dock = dock;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, p2, tf) == LNV_OK);

    d = lnv_dock_panel_desc_default();
    d.panel_id = "main";
    d.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    d.panel_id = "editor";
    d.content = p2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, "main", LNV_DOCK_DROP_CENTER, 0.5f));

    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, js, strlen(js)));
    LNV_CHECK_EQ_INT(hm.live_windows, 1);
    hm.ime_calls = 0;
    hm.last_ime_enabled = false;
    hm.last_ime_vp = LNV_VIEWPORT_MAIN;
    dfh_step_(&f, 800.0f, 600.0f, 16);
    LNV_CHECK_OK(lnv_ui_set_active_viewport(f.ui, hm.last_vp));
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
    LNV_CHECK(hm.ime_calls > 0 && hm.last_ime_vp == hm.last_vp && hm.last_ime_enabled);

    pro_fx_destroy_(&f);
}

/* PR C (34#3): lnv_node_detach must reject VIEWPORT_ROOT nodes with LNV_ERR_PRECONDITION. */
static void test_pro_dock_space_prC_detach_viewport_root_rejected(void)
{
    ProFx_ f;
    DockFloatHostMock_ hm;
    LnvUiHostServices host;
    LnvNode dock = {0u}, p1 = {0u};
    LnvDockPanelDesc d;
    bool is_fl = false;
    LnvEvent ev;

    memset(&hm, 0, sizeof(hm));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &hm;
    host.create_floating_window = dfh_create_;
    host.destroy_floating_window = dfh_destroy_;
    host.set_text_input_viewport = dfh_ime_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));
    hm.ui = f.ui;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock) == LNV_OK);
    hm.dock = dock;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    d = lnv_dock_panel_desc_default();
    d.panel_id = "editor";
    d.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "editor", lnv_rect(20.0f, 20.0f, 320.0f, 220.0f)));
    LNV_CHECK_EQ_INT(hm.live_windows, 1);

    LNV_CHECK_EQ_INT(lnv_node_detach(f.ui, p1), LNV_ERR_PRECONDITION);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, hm.last_vp, &ev));
    dfh_step_(&f, 800.0f, 600.0f, 16);
    LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui, dock, "editor", &is_fl));
    LNV_CHECK(!is_fl);
    LNV_CHECK_EQ_INT(hm.live_windows, 0);

    pro_fx_destroy_(&f);
}

typedef struct TaMockClip_ {
    char text[4096];
    size_t len;
} TaMockClip_;

static LnvResult ta_mock_set_clip_(void *user, const char *utf8)
{
    TaMockClip_ *mc = (TaMockClip_ *)user;
    size_t n = utf8 != NULL ? strlen(utf8) : 0u;
    if (n >= sizeof(mc->text)) n = sizeof(mc->text) - 1u;
    if (n > 0u) memcpy(mc->text, utf8, n);
    mc->text[n] = '\0';
    mc->len = n;
    return LNV_OK;
}

static LnvResult ta_mock_get_clip_(void *user, LnvStrBuf *out)
{
    TaMockClip_ *mc = (TaMockClip_ *)user;
    lnv_strbuf_clear(out);
    if (mc->len > 0u) return lnv_strbuf_append(out, lnv_str_make(mc->text, mc->len));
    return LNV_OK;
}

static void ta_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t ts_ms)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts_ms * LNV_NS_PER_MS;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void ta_push_text_(LnvUi *ui, const char *utf8, int64_t ts_ms)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = ts_ms * LNV_NS_PER_MS;
    ev.u.text.text = utf8;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void ta_push_editing_(LnvUi *ui, const char *utf8, int32_t cursor, int32_t sel_len, int64_t ts_ms)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = ts_ms * LNV_NS_PER_MS;
    ev.u.editing.text = utf8;
    ev.u.editing.cursor = cursor;
    ev.u.editing.selection_length = sel_len;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void ta_step_frame_(LnvUi *ui, float w, float h, int64_t ts_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = ts_ms * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

/* The text can come from this very program, which makes it only now (LnvDataOffer.provide): the control is in the middle of its work,
 * so that nothing in the UI may change (RFC-0040 §7.4). */
typedef struct TaMakes_ {
    LnvUi *ui;
    LnvNode ta, tf;
    uint32_t asked;
} TaMakes_;

static LnvResult ta_makes_text_(void *user, LnvStrBuf *out)
{
    TaMakes_ *m = (TaMakes_ *)user;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    m->asked++;
    LNV_CHECK_EQ_INT(lnv_node_set_string(m->ui, m->tf, LNV_PROP_TEXT, "changed"), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_text_area_set_text(m->ui, m->ta, "changed", 7u), LNV_ERR_PRECONDITION);
    lnv_node_destroy(m->ui, m->ta);                                        /* is refused, too */
    LNV_CHECK_EQ_INT(lnv_ui_begin_frame(m->ui, &fi), LNV_ERR_PRECONDITION);
    return lnv_strbuf_append_cstr(out, "made");
}

static void test_pro_paste_what_is_made_now(void)
{
    ProFx_ f;
    TaMakes_ m;
    LnvUiHostServices hs;
    char buf[64];
    size_t written = 0u;
    const char *text;
    memset(&m, 0, sizeof(m));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &m;
    hs.get_clipboard_text = ta_makes_text_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));
    m.ui = f.ui;
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &m.ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &m.tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, m.ta));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, m.tf));
    ta_step_frame_(f.ui, 300.0f, 300.0f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, m.ta, LNV_FOCUS_PROGRAM));
    ta_push_key_(f.ui, (LnvKey)'v', LNV_MOD_PRIMARY, 32);
    ta_step_frame_(f.ui, 300.0f, 300.0f, 48);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, m.ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(m.asked == 1u && written == 4u && memcmp(buf, "made", 4u) == 0);
    LNV_CHECK_OK(lnv_node_focus(f.ui, m.tf, LNV_FOCUS_PROGRAM));
    ta_push_key_(f.ui, (LnvKey)'v', LNV_MOD_PRIMARY, 64);
    ta_step_frame_(f.ui, 300.0f, 300.0f, 80);
    text = lnv_node_get_string(f.ui, m.tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(m.asked == 2u && text != NULL && strcmp(text, "made") == 0);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, m.tf, LNV_PROP_TEXT, "changed"));   /* it was only for the time of the call */
    pro_fx_destroy_(&f);
}

static void test_pro_text_area_e2e_keyboard(void)
{
    ProFx_ f;
    TaMockClip_ clip;
    LnvUiHostServices hs;
    LnvNode ta = {0u}, next_btn = {0u};
    char buf[512];
    size_t written = 0u, byte_len = 0u;
    LnvTextRange rng = {0u, 0u};
    int64_t ts = 16;

    memset(&clip, 0, sizeof(clip));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &clip;
    hs.set_clipboard_text = ta_mock_set_clip_;
    hs.get_clipboard_text = ta_mock_get_clip_;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &next_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(110.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_WORD_WRAP, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, next_btn));
    ta_step_frame_(f.ui, 300.0f, 300.0f, ts);

    /* Focus TextArea; acceptTab=false lets Tab move focus to next_btn. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_ACCEPT_TAB, false));
    ta_push_key_(f.ui, LNV_KEY_TAB, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK(lnv_ui_focused(f.ui).id == next_btn.id);

    /* acceptTab=true inserts literal '\t'. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_ACCEPT_TAB, true));
    ta_push_key_(f.ui, LNV_KEY_TAB, 0u, ++ts);
    ta_push_text_(f.ui, "A", ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "\tA") == 0);
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));

    /* CRLF atomic backspace & delete. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "a\r\nb", 4u));
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){3u, 3u}));
    ta_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "ab") == 0);
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "x\r\ny", 4u));
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){1u, 1u}));
    ta_push_key_(f.ui, LNV_KEY_DELETE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "xy") == 0);

    /* Combining mark (e + U+0301) and ZWJ sequence backspace atomically. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "e\xCC\x81Z", 4u));
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){3u, 3u}));
    ta_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "Z") == 0);
    {
        /* U+1F468 U+200D U+1F4BB (man technologist ZWJ emoji = 11 bytes). */
        const char zwj[] = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB!";
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, zwj, 12u));
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){11u, 11u}));
        ta_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
        LNV_CHECK(strcmp(buf, "!") == 0);
    }

    /* Word navigation + word delete (Option on macOS, Ctrl/Primary elsewhere). */
    {
#if defined(__APPLE__)
        const LnvKeyMods word_mod = LNV_MOD_ALT;
#else
        const LnvKeyMods word_mod = LNV_MOD_PRIMARY;
#endif
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "one two three", 13u));
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){0u, 0u}));
        ta_push_key_(f.ui, LNV_KEY_RIGHT, word_mod, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == 3u && rng.end_byte == 3u);
        ta_push_key_(f.ui, LNV_KEY_DELETE, word_mod, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
        LNV_CHECK(strcmp(buf, "onetwo three") == 0);
        ta_push_key_(f.ui, LNV_KEY_DELETE, word_mod, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
        LNV_CHECK(strcmp(buf, "one three") == 0);
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){9u, 9u}));
        ta_push_key_(f.ui, LNV_KEY_BACKSPACE, word_mod, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
        LNV_CHECK(strcmp(buf, "one ") == 0);
    }

    /* Ctrl/Cmd + A / C / X / V / Z / Y / Shift+Z. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "hello world", 11u));
    ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ta_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK(strcmp(clip.text, "hello world") == 0);
    ta_push_key_(f.ui, (LnvKey)'x', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &byte_len));
    LNV_CHECK(byte_len == 0u);
    ta_push_key_(f.ui, (LnvKey)'v', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "hello world") == 0);
    ta_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &byte_len));
    LNV_CHECK(byte_len == 0u);
    ta_push_key_(f.ui, (LnvKey)'y', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "hello world") == 0);
    ta_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, ++ts);
    ta_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY | LNV_MOD_SHIFT, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "hello world") == 0);

    /* Real wrapped line Up/Down preserving preferred_x, visual Home/End, Ctrl+Home/End, sem_unit_range. */
    {
        const char *wrapped = "alpha beta gamma delta epsilon\nhi\nomega sigma lambda theta";
        LnvSemanticId sid = lnv_semantic_id_node(ta);
        uint32_t us = 0u, ue = 0u, ps = 0u, pe = 0u;
        uint32_t c_start = 0u, c_down1 = 0u, c_end_row = 0u, c_home_row = 0u;
        LnvRect srects[8];
        uint32_t stotal = 0u;

        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, wrapped, strlen(wrapped)));
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        /* Verify visual wrapped line (unit 0) is strictly shorter than logical paragraph (unit 1). */
        LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 0u, 0u, &us, &ue));
        LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 1u, 0u, &ps, &pe));
        LNV_CHECK(us == 0u && ps == 0u && ue > 0u && ue < pe);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, sid, 0u, pe, srects, 8u, &stotal));
        LNV_CHECK(stotal >= 2u);

        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){0u, 0u}));
        ta_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        c_end_row = rng.start_byte;
        LNV_CHECK(c_end_row > 0u && c_end_row <= ue);
        ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        c_home_row = rng.start_byte;
        LNV_CHECK(c_home_row == 0u);

        /* Move to near end of visual row 0, then Down into wrapped row 1, then Down/Up. */
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){c_end_row, c_end_row}));
        c_start = c_end_row;
        ta_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        c_down1 = rng.start_byte;
        LNV_CHECK(c_down1 > c_start && c_down1 < pe);

        ta_push_key_(f.ui, LNV_KEY_END, LNV_MOD_PRIMARY, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == (uint32_t)strlen(wrapped));
        ta_push_key_(f.ui, LNV_KEY_HOME, LNV_MOD_PRIMARY, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == 0u);
    }

    /* IME preedit + commit + Esc cancel + focus loss cancel. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "ab", 2u));
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){1u, 1u}));
    ta_push_editing_(f.ui, "kan", 3, 0, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "ab") == 0);
    ta_push_editing_(f.ui, "xy", 2, 0, ++ts);
    ta_push_text_(f.ui, "Z", ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "aZb") == 0);
    ta_push_editing_(f.ui, "lost", 4, 0, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_node_focus(f.ui, next_btn, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "aZb") == 0);

    /* 33#18: maxLength quota enforced across multiple TEXT_INPUT events. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, ta, LNV_PROP_MAX_LENGTH, 5));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "", 0u));
    ta_push_text_(f.ui, "abc", ++ts);
    ta_push_text_(f.ui, "defg", ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "abcde") == 0);

    /* 33#3: external LNV_PROP_TEXT obeys maxLength and clears undo. */
    LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, (LnvTextRange){0u, 1u}, "Q", 1u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, ta, LNV_PROP_TEXT, "123456789"));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "12345") == 0);
    LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "12345") == 0);

    /* 33#17: failed set_text preserves existing document and undo history. */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, ta, LNV_PROP_MAX_LENGTH, 0));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "alpha", 5u));
    LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, (LnvTextRange){5u, 5u}, "beta", 4u));
    f.stats.fail_after = 0;
    LNV_CHECK(lnv_text_area_set_text(f.ui, ta, "fail", 4u) == LNV_ERR_OUT_OF_MEMORY);
    f.stats.fail_after = -1;
    LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "alpha") == 0);

    /* 33#15: non-finite lineHeight rejected at property layer; non-finite wheel_y safely ignored. */
    LNV_CHECK(lnv_node_set_float(f.ui, ta, LNV_PROP_LINE_HEIGHT, (float)NAN) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_node_set_float(f.ui, ta, LNV_PROP_LINE_HEIGHT, (float)INFINITY) == LNV_ERR_INVALID_ARGUMENT);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_WHEEL;
        ev.timestamp_ns = (++ts) * LNV_NS_PER_MS;
        ev.u.pointer.x = 20.0f;
        ev.u.pointer.y = 20.0f;
        ev.u.pointer.wheel_y = (float)INFINITY;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    }
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));

    /* 33#19: lazy LNV_PROP_TEXT read succeeds up to 16 MiB, returns LIMIT_EXCEEDED above 16 MiB. */
    {
        const size_t lim = (size_t)LNV_UI_MAX_STRING_BYTES;
        char *big = (char *)malloc(lim + 1u);
        LnvValue got_v;
        LNV_REQUIRE(big != NULL);
        memset(big, 'x', lim + 1u);
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, big, lim));
        memset(&got_v, 0, sizeof(got_v));
        LNV_CHECK_OK(lnv_node_get(f.ui, ta, LNV_PROP_TEXT, &got_v));
        LNV_CHECK(got_v.type == LNV_VALUE_STRING && got_v.u.str.len == lim);
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, big, lim + 1u));
        LNV_CHECK(lnv_node_get(f.ui, ta, LNV_PROP_TEXT, &got_v) == LNV_ERR_LIMIT_EXCEEDED);
        free(big);
    }

    /* 100k-line document scroll stability + PageUp/PageDown + verify. */
    {
        const uint32_t lines_100k = 100000u;
        size_t sz = (size_t)lines_100k * 2u;
        char *doc = (char *)malloc(sz);
        uint32_t k;
        LNV_REQUIRE(doc != NULL);
        for (k = 0u; k < lines_100k; ++k) {
            doc[(size_t)k * 2u] = 'a';
            doc[(size_t)k * 2u + 1u] = (k + 1u == lines_100k) ? 'b' : '\n';
        }
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, doc, sz));
        free(doc);
        LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, ta, 50000u));
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){100000u, 100000u}));
        ta_push_key_(f.ui, LNV_KEY_PAGEDOWN, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte > 100000u);
        ta_push_key_(f.ui, LNV_KEY_PAGEUP, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void ta_push_ptr_(LnvUi *ui, uint32_t type, LnvPointerButton btn, float x, float y,
                         uint32_t clicks, float wheel_y, int64_t ts_ms)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts_ms * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = btn;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = clicks;
    ev.u.pointer.wheel_y = wheel_y;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void test_pro_text_area_e2e_mouse(void)
{
    ProFx_ f;
    TaMockClip_ clip;
    LnvUiHostServices hs;
    LnvNode ta = {0u}, tf = {0u}, col = {0u};
    LnvTextRange rng = {0u, 0u};
    char buf[256];
    size_t written = 0u;
    int64_t ts = 16;
    LnvUiNode_ *ta_n;
    LnvRect tb;
    LnvSemanticId sid;
    uint32_t hit = 0u;

    memset(&clip, 0, sizeof(clip));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &clip;
    hs.set_clipboard_text = ta_mock_set_clip_;
    hs.get_clipboard_text = ta_mock_get_clip_;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, col, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_WORD_WRAP, true));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, col));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, ta));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, tf));
    LNV_CHECK_OK(lnv_text_area_set_text(
        f.ui, ta, "alpha beta gamma delta epsilon\nsecond line\nthird line\nfourth line\nfifth line", 76u));
    ta_step_frame_(f.ui, 300.0f, 300.0f, ts);

    ta_n = lnv_ui_get_node_(f.ui, ta);
    LNV_REQUIRE(ta_n != NULL);
    tb = ta_n->layout.bounds;
    sid = lnv_semantic_id_node(ta);

    /* Hit test + click on second wrapped sub-row matches semantic hit_test. */
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, sid, lnv_vec2(tb.x + 20.0f, tb.y + 30.0f), &hit));
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 20.0f, tb.y + 30.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, tb.x + 20.0f, tb.y + 30.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
    LNV_CHECK(rng.start_byte == hit && rng.end_byte == hit);

    /* Drag selection across text + wheel scroll. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 12.0f, tb.y + 12.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, tb.x + 95.0f, tb.y + 30.0f, 0u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, tb.x + 95.0f, tb.y + 30.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
    LNV_CHECK(rng.end_byte > rng.start_byte);

    /* Double-click selects word; triple-click selects entire logical line incl. '\n'. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 14.0f, tb.y + 12.0f, 2u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, tb.x + 14.0f, tb.y + 12.0f, 2u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u); /* "alpha" */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 14.0f, tb.y + 12.0f, 3u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, tb.x + 14.0f, tb.y + 12.0f, 3u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 31u);

    /* Wheel scroll moves viewport downward (verified via semantic hit-test offset). */
    {
        uint32_t hit_before = 0u, hit_after = 0u;
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true); /* the wheel moves at once */
        LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, sid, lnv_vec2(tb.x + 12.0f, tb.y + 12.0f), &hit_before));
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_WHEEL, 0u, tb.x + 20.0f, tb.y + 20.0f, 0u, -2.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, sid, lnv_vec2(tb.x + 12.0f, tb.y + 12.0f), &hit_after));
        LNV_CHECK(hit_after > hit_before);
    }

    /* Right-click context menu on TextArea: opens popup, Copy works via clicking menu item. */
    LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, ta, 0u));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "MenuCopyTest", 12u));
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){0u, 8u}));
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_RIGHT, tb.x + 20.0f, tb.y + 14.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_RIGHT, tb.x + 20.0f, tb.y + 14.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    {
        const LnvUiPopupEntry_ *pe;
        LnvUiNode_ *pop_n;
        LnvUiNode_ *copy_n;
        LNV_REQUIRE(f.ui->popups.count >= 1u);
        pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        pop_n = lnv_ui_get_node_(f.ui, pe->content);
        LNV_REQUIRE(pop_n != NULL);
        /* Child 0 = Cut, Child 1 = Copy, Child 2 = Paste, Child 3 = Select All. */
        copy_n = lnv_ui_get_node_(f.ui, pop_n->first_child);
        if (copy_n != NULL && copy_n->widget_id == LNV_WIDGET_COLUMN) {
            copy_n = lnv_ui_get_node_(f.ui, copy_n->first_child);
        }
        LNV_REQUIRE(copy_n != NULL);
        copy_n = lnv_ui_get_node_(f.ui, copy_n->next_sibling); /* Copy */
        LNV_REQUIRE(copy_n != NULL);
        {
            /* copy_n->layout.bounds is relative to its container when inside a Panel/Column;
             * sum ancestor origins up to root (or pop_n is already in viewport coords). */
            LnvRect cb = copy_n->layout.bounds;
            const LnvUiNode_ *anc = lnv_ui_get_node_(f.ui, copy_n->parent);
            while (anc != NULL && anc->parent.id != 0u) {
                cb.x += anc->layout.bounds.x;
                cb.y += anc->layout.bounds.y;
                anc = lnv_ui_get_node_(f.ui, anc->parent);
            }
            ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, cb.x + cb.w * 0.5f, cb.y + cb.h * 0.5f, 1u, 0.0f, ++ts);
            ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, cb.x + cb.w * 0.5f, cb.y + cb.h * 0.5f, 1u, 0.0f, ++ts);
            ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        }
        LNV_CHECK(strcmp(clip.text, "MenuCopy") == 0);
    }

    /* Right-click context menu on TextField works via shared LnvTeContextMenu_. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "TfMenu"));
    {
        LnvUiNode_ *tf_n = lnv_ui_get_node_(f.ui, tf);
        LnvRect fb = tf_n->layout.bounds;
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_RIGHT, fb.x + 15.0f, fb.y + 10.0f, 1u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_RIGHT, fb.x + 15.0f, fb.y + 10.0f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
    }

    /* Read-only TextArea context menu opens without corrupting text. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_READ_ONLY, true));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, "MenuCopyTest") == 0);
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== ComboBox & Toast E2E Tests (T5-UI-05, RFC-0023 §2.2, §2.3 & §11) ======================= */

static void ct_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void ct_push_text_(LnvUi *ui, const char *txt, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = ts;
    ev.u.text.text = txt;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void ct_push_ptr_(LnvUi *ui, LnvEventType t, LnvPointerButton btn, float x, float y,
                         float wy, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = t;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = btn;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_y = wy;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static LnvRect ct_abs_bounds_(const LnvUi *ui, LnvNode node)
{
    return lnv_node_window_bounds(ui, node);
}

typedef struct CtSeqLog_ {
    LnvUi *ui;
    LnvNode host;
    uint32_t events[16];
    uint32_t reasons[16];
    uint64_t ids[16];
    uint32_t count;
    bool destroy_on_action;
} CtSeqLog_;

static void ct_on_toast_action_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    CtSeqLog_ *log = (CtSeqLog_ *)user;
    const LnvToastEventArgs *a = (const LnvToastEventArgs *)ev->args;
    LNV_CHECK(a != NULL && a->size >= sizeof(LnvToastEventArgs));
    if (log->count < 16u) {
        log->events[log->count] = LNV_UI_EVENT_TOAST_ACTION;
        log->reasons[log->count] = a ? a->reason : 99u;
        log->ids[log->count] = a ? a->toast_id : 0u;
        log->count++;
    }
    if (log->destroy_on_action) {
        (void)lnv_node_destroy(ui, log->host);
    }
}

static void ct_on_toast_close_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    CtSeqLog_ *log = (CtSeqLog_ *)user;
    const LnvToastEventArgs *a = (const LnvToastEventArgs *)ev->args;
    LNV_UNUSED(ui);
    LNV_CHECK(a != NULL && a->size >= sizeof(LnvToastEventArgs));
    if (log->count < 16u) {
        log->events[log->count] = LNV_UI_EVENT_CLOSE;
        log->reasons[log->count] = a ? a->reason : 99u;
        log->ids[log->count] = a ? a->toast_id : 0u;
        log->count++;
    }
}

typedef struct CtSelCtx_ {
    LnvUi *ui;
    LnvNode cb;
    uint32_t fires;
    bool destroy_cb;
} CtSelCtx_;

static void ct_on_sel_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    CtSelCtx_ *c = (CtSelCtx_ *)user;
    LNV_UNUSED(ev);
    c->fires++;
    if (c->destroy_cb) {
        (void)lnv_node_destroy(ui, c->cb);
    }
}

static LnvResult ct_big_format_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    char tmp[32];
    LNV_UNUSED(user);
    LNV_UNUSED(m);
    (void)snprintf(tmp, sizeof(tmp), "Row %u", (unsigned)index);
    return lnv_strbuf_append_cstr(out, tmp);
}

static void test_pro_combo_box_e2e_keyboard(void)
{
    ProFx_ f;
    LnvNode cb = {0u};
    const char *items[8] = {"Alpha", "Beta", "Gamma", "Green Tea", "Green Apple", "Delta", "Epsilon", "Zeta"};
    LnvSemanticId sub_ids[16];
    uint32_t sub_count = 0u;
    LnvSemanticInfo info;
    LnvSemanticId focused_sem;
    LnvValue lv;
    int64_t ts = 1000000LL;
    CbTestModel_ big_model;
    LnvUiStringEntry ovr[1];

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    /* Non-finite maxDropdownHeight must fall back safely. */
    memset(&lv, 0, sizeof(lv));
    lv.type = LNV_VALUE_LENGTH;
    lv.u.length = lnv_length_dp((float)NAN);
    (void)lnv_node_set(f.ui, cb, LNV_PROP_MAX_DROPDOWN_HEIGHT, &lv);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, items, 8u));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts);

    /* Keyboard focus & open via Alt+Down. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_TAB));
    ct_push_key_(f.ui, LNV_KEY_DOWN, LNV_MOD_ALT, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));

    /* Active-descendant & virtual children semantics exposed when open. */
    sub_count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(cb), sub_ids, 16u);
    LNV_CHECK(sub_count == 8u);
    focused_sem = lnv_ui_semantic_focused(f.ui);
    LNV_CHECK(focused_sem.node.id == cb.id && focused_sem.sub_id == 1u);

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, sub_ids[2], &info));
    LNV_CHECK(info.base.role == LNV_ROLE_LIST_ITEM);
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Gamma") == 0);

    /* Navigate Home / Down / PageDown / End / PageUp / Up (highlight only while open) / Enter (commits). */
    ct_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == -1);
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).sub_id == 8u);

    ct_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == -1);
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).sub_id == 1u);

    ct_push_key_(f.ui, LNV_KEY_PAGEDOWN, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).sub_id == 6u);

    ct_push_key_(f.ui, LNV_KEY_PAGEUP, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).sub_id == 1u);

    ct_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 1);

    /* Semantic select selects item and closes popup. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(cb), LNV_SEM_ACTION_EXPAND, NULL));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(cb, 3u), LNV_SEM_ACTION_SELECT, NULL));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 2);

    /* Filterable mode: internal TextField owns focus, Space stays in filter text, Backspace narrows/widens, empty state uses override. */
    ovr[0].id = LNV_UI_STR_COMBO_EMPTY;
    ovr[0].utf8 = "Nothing matched";
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, ovr, 1u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, true));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    {
        const LnvUiNode_ *cbn = lnv_ui_get_node_(f.ui, cb);
        LNV_REQUIRE(cbn != NULL && cbn->first_child.id != 0u);
        LNV_CHECK(lnv_ui_focused(f.ui).id == cbn->first_child.id);
    }
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    /* Select existing item text ("Gamma") before typing filter so filter becomes "green ". */
    ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ct_push_text_(f.ui, "green ", ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    sub_count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(cb), sub_ids, 16u);
    LNV_CHECK(sub_count == 3u); /* 2 filtered items ("Green Tea", "Green Apple") + internal TextField */
    /* Typing alone must NOT commit selectedIndex (still 2). */
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 2);

    /* Down moves highlight inside filtered list without committing until Enter. */
    ct_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 2);

    /* Filter to zero matches -> shows empty-state Text with overridden string. */
    ct_push_text_(f.ui, "zzz", ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    sub_count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(cb), sub_ids, 16u);
    LNV_CHECK(sub_count == 1u); /* 0 filtered items + internal TextField */
    LNV_REQUIRE(f.ui->popups.count >= 1u);
    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        const LnvUiNode_ *pn = lnv_ui_get_node_(f.ui, pe->content);
        const LnvUiNode_ *ch = pn ? lnv_ui_get_node_(f.ui, pn->first_child) : NULL;
        LNV_REQUIRE(ch != NULL && ch->widget_id == LNV_WIDGET_TEXT);
        LNV_CHECK(strcmp(lnv_node_get_string(f.ui, ch->self_handle, LNV_PROP_TEXT, NULL), "Nothing matched") == 0);
    }

    /* Backspace 3 times removes "zzz", restoring 2 "green " matches! */
    ct_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
    ct_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
    ct_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    sub_count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(cb), sub_ids, 16u);
    LNV_CHECK(sub_count == 3u); /* 2 filtered items + internal TextField */

    /* 10,000-row LnvListModel uses O(1) identity adapter cleanly (read-only mode). */
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, false));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, false));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    big_model.base.vtbl = &k_cb_model_vtbl_;
    big_model.count = 10000u;
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &big_model.base, ct_big_format_, NULL));
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    ct_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 9999);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &info));
    LNV_CHECK(info.base.value_text != NULL && strcmp(info.base.value_text, "Row 9999") == 0);

    /* Re-entrant destroy inside onSelectionChange must stay ASan-clean. */
    {
        CtSelCtx_ sc;
        sc.ui = f.ui;
        sc.cb = cb;
        sc.fires = 0u;
        sc.destroy_cb = true;
        LNV_CHECK_OK(lnv_node_on(f.ui, cb, LNV_UI_EVENT_SELECTION_CHANGE, 0u, ct_on_sel_change_, &sc, NULL));
        ct_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
        pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
        LNV_CHECK(sc.fires == 1u);
        LNV_CHECK(!lnv_node_is_valid(f.ui, cb));
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_combo_box_e2e_mouse(void)
{
    ProFx_ f;
    LnvNode cb = {0u};
    const char *items[12] = {
        "Item 0", "Item 1", "Item 2", "Item 3", "Item 4", "Item 5",
        "Item 6", "Item 7", "Item 8", "Item 9", "Item 10", "Item 11"
    };
    LnvRect cbb;
    int64_t ts = 2000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(138.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, items, 12u));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts);
    cbb = ct_abs_bounds_(f.ui, cb);

    /* Click ComboBox to open dropdown popup backed by ListView. */
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, cbb.x + 40.0f, cbb.y + 16.0f, 0.0f, ++ts);
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, cbb.x + 40.0f, cbb.y + 16.0f, 0.0f, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    LNV_REQUIRE(f.ui->popups.count >= 1u);

    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        const LnvUiNode_ *pn = lnv_ui_get_node_(f.ui, pe->content);
        const LnvUiNode_ *lv = pn ? lnv_ui_get_node_(f.ui, pn->first_child) : NULL;
        LnvRect lb;
        LNV_REQUIRE(lv != NULL && lv->widget_id == LNV_WIDGET_LIST_VIEW);
        LNV_CHECK(lv->child_count >= 3u);
        lb = ct_abs_bounds_(f.ui, lv->self_handle);

        /* Hover and click row 2 ("Item 2", ~y = lb.y + 2 * 32 + 16). */
        ct_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 0u, lb.x + 50.0f, lb.y + 80.0f, 0.0f, ++ts);
        ct_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, lb.x + 50.0f, lb.y + 80.0f, 0.0f, ++ts);
        ct_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, lb.x + 50.0f, lb.y + 80.0f, 0.0f, ++ts);
        pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 2);
        LNV_CHECK(lnv_ui_focused(f.ui).id == cb.id);
    }

    /* Reopen and wheel-scroll inside ListView dropdown, then click outside to light-dismiss. */
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, cbb.x + 40.0f, cbb.y + 16.0f, 0.0f, ++ts);
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, cbb.x + 40.0f, cbb.y + 16.0f, 0.0f, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        const LnvUiNode_ *pn = lnv_ui_get_node_(f.ui, pe->content);
        const LnvUiNode_ *lv = pn ? lnv_ui_get_node_(f.ui, pn->first_child) : NULL;
        LnvRect lb;
        LNV_REQUIRE(lv != NULL);
        lb = ct_abs_bounds_(f.ui, lv->self_handle);
        ct_push_ptr_(f.ui, LNV_EVENT_POINTER_WHEEL, 0u, lb.x + 50.0f, lb.y + 40.0f, -4.0f, ++ts);
        pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
        LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        /* Click outside popup -> light-dismiss closes without changing selection. */
        ct_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, 550.0f, 350.0f, 0.0f, ++ts);
        ct_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, 550.0f, 350.0f, 0.0f, ++ts);
        pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        LNV_CHECK(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX) == 2);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_toast_e2e_keyboard(void)
{
    ProFx_ f;
    LnvNode col = {0u}, tf = {0u}, toast = {0u};
    CtSeqLog_ log;
    LnvToastDesc d;
    uint64_t id1 = 0u, id2 = 0u, id3 = 0u, id4 = 0u, id5 = 0u;
    int64_t ts = 3000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, col));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, col, tf));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, toast, LNV_PROP_MAX_VISIBLE, 2));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, toast));

    memset(&log, 0, sizeof(log));
    log.ui = f.ui;
    log.host = toast;
    LNV_CHECK_OK(lnv_node_on(f.ui, toast, LNV_UI_EVENT_TOAST_ACTION, 0u, ct_on_toast_action_, &log, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, toast, LNV_UI_EVENT_CLOSE, 0u, ct_on_toast_close_, &log, NULL));

    /* Invalid severity and live_region must fail cleanly. */
    d = lnv_toast_desc_default();
    d.message_utf8 = "bad";
    d.severity = 99u;
    LNV_CHECK(lnv_toast_host_push(f.ui, toast, &d, NULL) == LNV_ERR_INVALID_ARGUMENT);
    d = lnv_toast_desc_default();
    d.message_utf8 = "bad";
    d.live_region = 42u;
    LNV_CHECK(lnv_toast_host_push(f.ui, toast, &d, NULL) == LNV_ERR_INVALID_ARGUMENT);

    /* Focus TextField and confirm pushing persistent Toast never steals focus. */
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_TAB));
    d = lnv_toast_desc_default();
    d.title_utf8 = "Saved";
    d.message_utf8 = "Document saved.";
    d.action_label = "Undo";
    d.duration_ms = 0u;
    d.dismissible = true;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id1));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_ui_focused(f.ui).id == tf.id);

    /* Tab moves focus into internal action Button; Esc dismisses persistent toast with reason=1. */
    ct_push_key_(f.ui, LNV_KEY_TAB, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_ui_focused(f.ui).id != tf.id && lnv_ui_focused(f.ui).id != toast.id);
    ct_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(log.count == 1u && log.events[0] == LNV_UI_EVENT_CLOSE &&
              log.reasons[0] == 1u && log.ids[0] == id1);

    /* Push another persistent toast, Tab into action Button, Enter fires TOAST_ACTION then CLOSE(reason=2). */
    log.count = 0u;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id2));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_TAB));
    ct_push_key_(f.ui, LNV_KEY_TAB, 0u, ++ts);
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(log.count == 2u);
    LNV_CHECK(log.events[0] == LNV_UI_EVENT_TOAST_ACTION && log.ids[0] == id2);
    LNV_CHECK(log.events[1] == LNV_UI_EVENT_CLOSE && log.reasons[1] == 2u && log.ids[1] == id2);

    /* Verify API dismiss (reason=3) and eviction (reason=4) and timeout (reason=0). */
    log.count = 0u;
    d.action_label = NULL;
    d.duration_ms = 0u;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id3));
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id4));
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id5)); /* evicts id3 -> reason 4 */
    LNV_CHECK_OK(lnv_toast_host_dismiss(f.ui, toast, id4));    /* API dismiss -> reason 3 */
    LNV_CHECK(log.count == 2u);
    LNV_CHECK(log.events[0] == LNV_UI_EVENT_CLOSE && log.reasons[0] == 4u && log.ids[0] == id3);
    LNV_CHECK(log.events[1] == LNV_UI_EVENT_CLOSE && log.reasons[1] == 3u && log.ids[1] == id4);
    LNV_CHECK_OK(lnv_toast_host_dismiss(f.ui, toast, id5));

    /* Timeout -> reason 0 (virtual clock starts on first frame after push, 43#10). */
    log.count = 0u;
    d.duration_ms = 1u;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id1));
    {
        int64_t t0 = lnv_time_now_ns();
        pro_step_frame_(f.ui, 600.0f, 400.0f, t0);
        pro_step_frame_(f.ui, 600.0f, 400.0f, t0 + 500000000LL);
    }
    LNV_CHECK(log.count == 1u && log.events[0] == LNV_UI_EVENT_CLOSE &&
              log.reasons[0] == 0u && log.ids[0] == id1);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_toast_e2e_mouse(void)
{
    ProFx_ f;
    LnvNode toast = {0u};
    CtSeqLog_ log;
    LnvToastDesc d;
    uint64_t id1 = 0u;
    LnvRect close_r_tr, close_r_bc, close_r_rtl, act_r;
    int64_t ts = 4000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, toast, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, toast, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, toast));

    memset(&log, 0, sizeof(log));
    log.ui = f.ui;
    log.host = toast;
    LNV_CHECK_OK(lnv_node_on(f.ui, toast, LNV_UI_EVENT_TOAST_ACTION, 0u, ct_on_toast_action_, &log, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, toast, LNV_UI_EVENT_CLOSE, 0u, ct_on_toast_close_, &log, NULL));

    d = lnv_toast_desc_default();
    d.title_utf8 = "Update";
    d.message_utf8 = "Version ready.";
    d.action_label = "Restart";
    d.duration_ms = 0u;
    d.dismissible = true;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id1));

    /* Placement moves internal buttons across topRight / bottomCenter / RTL topLeft. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, toast, LNV_PROP_PLACEMENT, LNV_PROP_PLACEMENT_TOP_RIGHT)); /* topRight */
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    {
        const LnvUiNode_ *tn = lnv_ui_get_node_(f.ui, toast);
        const LnvUiNode_ *b0 = tn ? lnv_ui_get_node_(f.ui, tn->first_child) : NULL; /* action_btn */
        const LnvUiNode_ *b1 = b0 ? lnv_ui_get_node_(f.ui, b0->next_sibling) : NULL; /* close_btn */
        LNV_REQUIRE(b0 != NULL && b1 != NULL);
        act_r = ct_abs_bounds_(f.ui, b0->self_handle);
        close_r_tr = ct_abs_bounds_(f.ui, b1->self_handle);
    }

    LNV_CHECK_OK(lnv_node_set_enum(f.ui, toast, LNV_PROP_PLACEMENT, LNV_PROP_PLACEMENT_BOTTOM_CENTER)); /* bottomCenter */
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    {
        const LnvUiNode_ *tn = lnv_ui_get_node_(f.ui, toast);
        const LnvUiNode_ *b0 = tn ? lnv_ui_get_node_(f.ui, tn->first_child) : NULL;
        const LnvUiNode_ *b1 = b0 ? lnv_ui_get_node_(f.ui, b0->next_sibling) : NULL;
        LNV_REQUIRE(b0 != NULL && b1 != NULL);
        close_r_bc = ct_abs_bounds_(f.ui, b1->self_handle);
        LNV_CHECK(close_r_bc.y > close_r_tr.y + 100.0f);
        LNV_CHECK(close_r_bc.x < close_r_tr.x - 50.0f);
    }

    LNV_CHECK_OK(lnv_node_set_enum(f.ui, toast, LNV_PROP_PLACEMENT, LNV_PROP_PLACEMENT_TOP_RIGHT));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, toast, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_RTL)); /* RTL mirrors to topLeft */
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    {
        const LnvUiNode_ *tn = lnv_ui_get_node_(f.ui, toast);
        const LnvUiNode_ *b0 = tn ? lnv_ui_get_node_(f.ui, tn->first_child) : NULL;
        const LnvUiNode_ *b1 = b0 ? lnv_ui_get_node_(f.ui, b0->next_sibling) : NULL;
        LNV_REQUIRE(b1 != NULL);
        close_r_rtl = ct_abs_bounds_(f.ui, b1->self_handle);
        LNV_CHECK(close_r_rtl.x < 100.0f && close_r_tr.x > 400.0f);
    }

    /* Switch back to LTR topRight and click close_btn directly -> CLOSE(reason=1). */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, toast, LNV_PROP_DIRECTION, 1u));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT,
                 close_r_tr.x + close_r_tr.w * 0.5f, close_r_tr.y + close_r_tr.h * 0.5f, 0.0f, ++ts);
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT,
                 close_r_tr.x + close_r_tr.w * 0.5f, close_r_tr.y + close_r_tr.h * 0.5f, 0.0f, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(log.count == 1u && log.events[0] == LNV_UI_EVENT_CLOSE &&
              log.reasons[0] == 1u && log.ids[0] == id1);

    /* Click action_btn directly -> TOAST_ACTION then CLOSE(reason=2), even when action destroys host. */
    log.count = 0u;
    log.destroy_on_action = true;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &id1));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT,
                 act_r.x + act_r.w * 0.5f, act_r.y + act_r.h * 0.5f, 0.0f, ++ts);
    ct_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT,
                 act_r.x + act_r.w * 0.5f, act_r.y + act_r.h * 0.5f, 0.0f, ++ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ++ts);
    LNV_CHECK(log.count == 1u && log.events[0] == LNV_UI_EVENT_TOAST_ACTION && log.ids[0] == id1);
    LNV_CHECK(!lnv_node_is_valid(f.ui, toast));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr335OrderRec_ {
    LnvUi *ui;
    LnvNode ta;
    uint32_t seq[8];
    uint32_t count;
    LnvPropId last_val_prop;
    LnvValueType last_old_type;
    LnvValueType last_new_type;
    char observed_text[64];
    uint32_t prop_chg_hits;
    bool saw_text_prop_chg;
    LnvPropId last_prop_chg;
    char prop_chg_text[64];
} Pr335OrderRec_;

static void pr335_val_chg_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Pr335OrderRec_ *r = (Pr335OrderRec_ *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    size_t len = 0u;
    const char *s;
    if (r->count < 8u) r->seq[r->count++] = LNV_UI_EVENT_VALUE_CHANGED;
    if (a != NULL) {
        r->last_val_prop = a->property;
        r->last_old_type = a->old_value.type;
        r->last_new_type = a->new_value.type;
    }
    s = lnv_node_get_string(ui, r->ta, LNV_PROP_TEXT, &len);
    if (s != NULL && len < sizeof(r->observed_text)) {
        memcpy(r->observed_text, s, len);
        r->observed_text[len] = '\0';
    }
}

static void pr335_chg_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Pr335OrderRec_ *r = (Pr335OrderRec_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (r->count < 8u) r->seq[r->count++] = LNV_UI_EVENT_CHANGE;
}

static void pr335_prop_chg_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Pr335OrderRec_ *r = (Pr335OrderRec_ *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    r->prop_chg_hits++;
    if (a != NULL) {
        r->last_prop_chg = a->property;
        if (a->property == LNV_PROP_TEXT) {
            r->saw_text_prop_chg = true;
            if (a->new_value.type == LNV_VALUE_STRING && a->new_value.u.str.ptr != NULL &&
                a->new_value.u.str.len < sizeof(r->prop_chg_text)) {
                memcpy(r->prop_chg_text, a->new_value.u.str.ptr, a->new_value.u.str.len);
                r->prop_chg_text[a->new_value.u.str.len] = '\0';
            }
        }
    }
}

static void test_pro_pr335_review_fixes(void)
{
    ProFx_ f;
    TaMockClip_ clip;
    LnvUiHostServices hs;
    LnvNode ta = {0u}, tf = {0u}, ta_bind = {0u}, ta_ev = {0u};
    LnvStore *store = NULL;
    LnvTextRange rng = {0u, 0u};
    int64_t ts = 16;

    memset(&clip, 0, sizeof(clip));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &clip;
    hs.set_clipboard_text = ta_mock_set_clip_;
    hs.get_clipboard_text = ta_mock_get_clip_;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));

    /* 1. Soft-wrap affinity: End/End, End/Home, Up progression, and click on right edge. */
    {
        char cjk[64 * 3 + 3];
        size_t i, pos = 0u, byte_len = 0u;
        uint32_t e0 = 0u, e1 = 0u, h0 = 0u, prev_c = 0u;
        LnvRect tb;
        LnvRect srects[16];
        uint32_t stotal = 0u;
        LnvSemanticId sid;

        for (i = 0u; i < 64u; ++i) {
            cjk[pos++] = (char)0xE4u;
            cjk[pos++] = (char)0xB8u;
            cjk[pos++] = (char)0x80u;
        }
        cjk[pos++] = '\n';
        cjk[pos++] = 'A';
        cjk[pos] = '\0';

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(220.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_WORD_WRAP, true));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, cjk, pos));
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);

        sid = lnv_semantic_id_node(ta);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, sid, 0u, (uint32_t)pos, srects, 16u, &stotal));
        LNV_REQUIRE(stotal >= 4u);

        /* End twice from offset 0 stays at row 0 end; Home returns to 0. */
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){0u, 0u}));
        ta_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        e0 = rng.start_byte;
        LNV_CHECK(e0 > 0u && e0 < 64u * 3u);

        ta_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        e1 = rng.start_byte;
        LNV_CHECK_EQ_U64(e1, e0);

        ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        h0 = rng.start_byte;
        LNV_CHECK_EQ_U64(h0, 0u);

        /* Repeated Up from document end must strictly decrease to 0 (never stuck at wrap edge). */
        LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &byte_len));
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){(uint32_t)byte_len, (uint32_t)byte_len}));
        prev_c = (uint32_t)byte_len;
        for (i = 0u; i < 20u && prev_c > 0u; ++i) {
            ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
            ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
            LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
            LNV_CHECK(rng.start_byte < prev_c);
            prev_c = rng.start_byte;
        }
        LNV_CHECK_EQ_U64(prev_c, 0u);

        /* Click right edge of visual row 2 -> Home goes to row 2 start (not row 3 start). */
        {
            uint32_t r2s = 0u, r2e = 0u, r3s = 0u, r3e = 0u;
            uint32_t r0s = 0u, r0e = 0u, r1s = 0u, r1e = 0u;
            LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 0u, 0u, &r0s, &r0e));
            LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 0u, r0e, &r1s, &r1e));
            LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 0u, r1e, &r2s, &r2e));
            LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 0u, r2e, &r3s, &r3e));
            LNV_UNUSED(r3e);
            tb = lnv_ui_get_node_(f.ui, ta)->layout.bounds;
            ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT,
                         tb.x + tb.w - 4.0f, srects[2].y + srects[2].h * 0.5f, 1u, 0.0f, ++ts);
            ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT,
                         tb.x + tb.w - 4.0f, srects[2].y + srects[2].h * 0.5f, 1u, 0.0f, ++ts);
            ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
            ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
            ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
            LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
            LNV_CHECK_EQ_U64(rng.start_byte, r2s);
        }
    }

    /* 2. Stale LNV_PROP_TEXT write bypasses equality fast-path; TWO_WAY binding & PROPERTY_CHANGED sync. */
    {
        size_t bl = 0u;
        LnvValue sv;
        LnvBindingDesc bd;
        Pr335OrderRec_ evr;
        memset(&evr, 0, sizeof(evr));

        LNV_CHECK_OK(lnv_node_set_string(f.ui, ta, LNV_PROP_TEXT, "hi"));
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){2u, 2u}));
        ta_push_text_(f.ui, "!", ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &bl));
        LNV_CHECK_EQ_U64(bl, 3u);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, ta, LNV_PROP_TEXT, "hi"));
        LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &bl));
        LNV_CHECK_EQ_U64(bl, 2u);

        LNV_REQUIRE(lnv_store_create(f.ctx, NULL, &store) == LNV_OK);
        memset(&sv, 0, sizeof(sv));
        sv.type = LNV_VALUE_STRING;
        sv.u.str.ptr = "hi";
        sv.u.str.len = 2u;
        LNV_CHECK_OK(lnv_store_set(store, "doc", &sv));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta_bind) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta_bind));
        bd = lnv_binding_desc_default();
        bd.model = lnv_store_model(store);
        bd.path = "doc";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, ta_bind, LNV_PROP_TEXT, &bd, NULL));
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta_bind, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta_bind, (LnvTextRange){2u, 2u}));
        ta_push_text_(f.ui, "abc", ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        memset(&sv, 0, sizeof(sv));
        LNV_CHECK_OK(lnv_store_get(store, "doc", &sv));
        LNV_CHECK(sv.type == LNV_VALUE_STRING && sv.u.str.len == 5u &&
                  memcmp(sv.u.str.ptr, "hiabc", 5u) == 0);

        /* 3. VALUE_CHANGED before CHANGE (NONE payloads) + PROPERTY_CHANGED subscription sync. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta_ev) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta_ev));
        evr.ui = f.ui;
        evr.ta = ta_ev;
        LNV_CHECK_OK(lnv_node_on(f.ui, ta_ev, LNV_UI_EVENT_VALUE_CHANGED, 0u,
                                 pr335_val_chg_cb_, &evr, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, ta_ev, LNV_UI_EVENT_CHANGE, 0u,
                                 pr335_chg_cb_, &evr, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, ta_ev, LNV_UI_EVENT_PROPERTY_CHANGED, 0u,
                                 pr335_prop_chg_cb_, &evr, NULL));
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta_ev, LNV_FOCUS_PROGRAM));
        ta_push_text_(f.ui, "z", ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK(evr.count >= 2u);
        LNV_CHECK_EQ_U64(evr.seq[0], LNV_UI_EVENT_VALUE_CHANGED);
        LNV_CHECK_EQ_U64(evr.seq[1], LNV_UI_EVENT_CHANGE);
        LNV_CHECK_EQ_U64(evr.last_val_prop, LNV_PROP_TEXT);
        LNV_CHECK_EQ_U64(evr.last_old_type, LNV_VALUE_NONE);
        LNV_CHECK_EQ_U64(evr.last_new_type, LNV_VALUE_NONE);
        LNV_CHECK(strcmp(evr.observed_text, "z") == 0);
        LNV_CHECK(evr.prop_chg_hits >= 1u);
        LNV_CHECK(evr.saw_text_prop_chg);
        LNV_CHECK(strcmp(evr.prop_chg_text, "z") == 0);
    }

    /* 4. Undo coalescing: 1500 sequential inserts < 1s undo in a single step. */
    {
        size_t i, bl = 0u;
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "", 0u));
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
        for (i = 0u; i < 1500u; ++i) {
            ts += 16;
            ta_push_text_(f.ui, "a", ts);
            if ((i & 15u) == 15u) ta_step_frame_(f.ui, 300.0f, 300.0f, ts);
        }
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &bl));
        LNV_CHECK_EQ_U64(bl, 1500u);
        ts += 1500;
        ta_push_text_(f.ui, "b", ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ts);
        LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &bl));
        LNV_CHECK_EQ_U64(bl, 1500u);
        LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &bl));
        LNV_CHECK_EQ_U64(bl, 0u);
    }

    /* 5. Double-click word & triple-click line drag anchor preservation (TextArea + TextField). */
    {
        const char *sample = "alpha beta gamma\nsecond line";
        LnvRect srects[4];
        uint32_t stotal = 0u;
        LnvSemanticId sid = lnv_semantic_id_node(ta);
        LnvRect tb;

        lnv_node_destroy(f.ui, ta_ev);
        lnv_node_destroy(f.ui, ta_bind);
        ta_ev.id = 0u;
        ta_bind.id = 0u;
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, sample, strlen(sample)));
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        tb = lnv_ui_get_node_(f.ui, ta)->layout.bounds;
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, sid, 0u, 5u, srects, 4u, &stotal));
        LNV_REQUIRE(stotal >= 1u);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT,
                     srects[0].x + 8.0f, srects[0].y + srects[0].h * 0.5f, 2u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT,
                     srects[0].x + 9.0f, srects[0].y + srects[0].h * 0.5f, 0u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, sid, 6u, 10u, srects, 4u, &stotal));
        LNV_REQUIRE(stotal >= 1u);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT,
                     srects[0].x + 8.0f, srects[0].y + srects[0].h * 0.5f, 0u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT,
                     srects[0].x + 8.0f, srects[0].y + srects[0].h * 0.5f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 10u);

        /* Triple-click line 0 + 1 DIP move keeps full line 0 selected. */
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, sid, 0u, 5u, srects, 4u, &stotal));
        LNV_REQUIRE(stotal >= 1u);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT,
                     srects[0].x + 8.0f, srects[0].y + srects[0].h * 0.5f, 3u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT,
                     srects[0].x + 9.0f, srects[0].y + srects[0].h * 0.5f, 0u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT,
                     srects[0].x + 9.0f, srects[0].y + srects[0].h * 0.5f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 17u);

        /* TextField double-click + 1 DIP move keeps full word selected. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "alpha beta"));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        tb = lnv_ui_get_node_(f.ui, tf)->layout.bounds;
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT,
                     tb.x + 12.0f, tb.y + tb.h * 0.5f, 2u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT,
                     tb.x + 13.0f, tb.y + tb.h * 0.5f, 0u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT,
                     tb.x + 13.0f, tb.y + tb.h * 0.5f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 300.0f, ++ts);
        {
            LnvSemanticInfo si = lnv_semantic_info_init();
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si));
            LNV_CHECK(si.has_text_selection && si.text_sel_start == 0u && si.text_sel_end == 5u);
        }
    }

    if (f.ui != NULL) {
        lnv_ui_destroy(f.ui);
        f.ui = NULL;
    }
    if (store != NULL) lnv_store_destroy(store);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_pr335_followups(void)
{
    ProFx_ f;
    TaMockClip_ clip;
    LnvUiHostServices hs;
    LnvNode ta = {0u}, tf = {0u};
    LnvTextRange rng = {0u, 0u};
    LnvRect tb;
    int64_t ts = 16;
    uint32_t i;

    /* 1. macOS vs non-macOS navigation modifier classification. */
    LNV_CHECK(lnv_te_is_word_mod_for_(LNV_MOD_ALT, true));
    LNV_CHECK(!lnv_te_is_word_mod_for_(LNV_MOD_SUPER, true));
    LNV_CHECK(lnv_te_is_line_mod_for_(LNV_MOD_SUPER, true));
    LNV_CHECK(lnv_te_is_doc_mod_for_(LNV_MOD_SUPER, true));
    LNV_CHECK(!lnv_te_is_line_mod_for_(LNV_MOD_ALT, true));
    LNV_CHECK(!lnv_te_is_doc_mod_for_(LNV_MOD_ALT, true));
    LNV_CHECK(lnv_te_is_word_mod_for_(LNV_MOD_CTRL, false));
    LNV_CHECK(!lnv_te_is_word_mod_for_(LNV_MOD_ALT, false));
    LNV_CHECK(!lnv_te_is_line_mod_for_(LNV_MOD_CTRL, false));
    LNV_CHECK(lnv_te_is_doc_mod_for_(LNV_MOD_CTRL, false));
    LNV_CHECK(lnv_te_is_context_menu_key_(LNV_TE_KEY_MENU, 0u));
    LNV_CHECK(lnv_te_is_context_menu_key_(LNV_TE_KEY_F10, LNV_MOD_SHIFT));
    LNV_CHECK(!lnv_te_is_context_menu_key_(LNV_TE_KEY_F10, 0u));

    memset(&clip, 0, sizeof(clip));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &clip;
    hs.set_clipboard_text = ta_mock_set_clip_;
    hs.get_clipboard_text = ta_mock_get_clip_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));

    /* 2. Menu key & Shift+F10 open context menu near caret on TextArea (incl. read-only) & TextField. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_WORD_WRAP, false));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    LNV_CHECK_OK(lnv_text_area_set_text(
        f.ui, ta,
        "line00\nline01\nline02\nline03\nline04\nline05\nline06\nline07\nline08\nline09\nline10\nline11",
        83u));
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 300.0f, 200.0f, ts);

    ta_push_key_(f.ui, LNV_TE_KEY_MENU, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK(f.ui->popups.count >= 1u);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK(f.ui->popups.count == 0u);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_READ_ONLY, true));
    ta_push_key_(f.ui, LNV_TE_KEY_F10, LNV_MOD_SHIFT, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK(f.ui->popups.count >= 1u);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK(f.ui->popups.count == 0u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_READ_ONLY, false));

    /* 3. Continuous drag-select auto-scroll timer on TextArea without further POINTER_MOVE. */
    tb = lnv_ui_get_node_(f.ui, ta)->layout.bounds;
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 12.0f, tb.y + 12.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, tb.x + 12.0f, tb.y + tb.h + 20.0f, 0u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    {
        uint32_t end_before = 0u, end_after = 0u;
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        end_before = rng.end_byte;
        for (i = 0u; i < 10u; ++i) {
            ts += 60;
            ta_step_frame_(f.ui, 300.0f, 200.0f, ts);
        }
        LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &rng));
        end_after = rng.end_byte;
        LNV_CHECK(end_after > end_before);
    }
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, tb.x + 12.0f, tb.y + tb.h + 20.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);

    /* 4. Cached code-point count under maxLength with multi-byte UTF-8, splice replace, undo/redo. */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "", 0u));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, ta, LNV_PROP_MAX_LENGTH, 6));
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
    ta_push_text_(f.ui, "A\xE4\xB8\xAD\xF0\x9F\x98\x80" "BCDE", ++ts); /* 7 cps -> clamped to 6 */
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    {
        char buf[64];
        size_t written = 0u;
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
        LNV_CHECK(strcmp(buf, "A\xE4\xB8\xAD\xF0\x9F\x98\x80" "BCD") == 0);
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
        /* Trying to insert at end must be rejected because cached count == 6. */
        ta_push_text_(f.ui, "X", ++ts);
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &written));
        LNV_CHECK(strcmp(buf, "A\xE4\xB8\xAD\xF0\x9F\x98\x80" "BCD") == 0);
        /* Replace 1-byte 'A' with 3-byte CJK + ASCII ('X' fits only 1 cp). */
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){0u, 1u}));
        ta_push_text_(f.ui, "\xE4\xB8\x80Z", ++ts);
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_undo(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_redo(f.ui, ta));
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta));
    }

    /* 5. TextField Shift+F10 context menu and continuous horizontal drag auto-scroll timer. */
    lnv_node_destroy(f.ui, ta);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);

    ta_push_key_(f.ui, LNV_TE_KEY_F10, LNV_MOD_SHIFT, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK(f.ui->popups.count >= 1u);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK(f.ui->popups.count == 0u);

    tb = lnv_ui_get_node_(f.ui, tf)->layout.bounds;
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 10.0f, tb.y + tb.h * 0.5f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, tb.x + tb.w + 20.0f, tb.y + tb.h * 0.5f, 0u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    {
        LnvSemanticInfo si0 = lnv_semantic_info_init(), si1 = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si0));
        for (i = 0u; i < 8u; ++i) {
            ts += 60;
            ta_step_frame_(f.ui, 300.0f, 200.0f, ts);
        }
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si1));
        LNV_CHECK(si1.text_sel_end > si0.text_sel_end);
    }
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, tb.x + tb.w + 20.0f, tb.y + tb.h * 0.5f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);

    /* 6. Regression (fuzz_text_field crash): shrinking text while drag_unit=WORD/LINE must not
     * leave stale drag_base_hi > len that causes heap-buffer-overflow on POINTER_MOVE + Ctrl+C. */
    {
        LnvNode ta2 = {0u};
        LnvSemanticInfo si = lnv_semantic_info_init();
        LnvRect ab;
        memset(&clip, 0, sizeof(clip));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "alpha beta gamma delta epsilon"));
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        tb = lnv_ui_get_node_(f.ui, tf)->layout.bounds;
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 10.0f, tb.y + tb.h * 0.5f, 3u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "hi"));
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, tb.x + 12.0f, tb.y + tb.h * 0.5f, 0u, 0.0f, ++ts);
        ta_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, ++ts);
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si));
        LNV_CHECK(si.text_sel_start <= 2u && si.text_sel_end <= 2u);
        LNV_CHECK(strlen(clip.text) <= 2u);

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta2) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, ta2, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, ta2, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta2, "one two three four five\nsecond line", 35u));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta2));
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta2, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        ab = lnv_ui_get_node_(f.ui, ta2)->layout.bounds;
        memset(&clip, 0, sizeof(clip));
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, ab.x + 10.0f, ab.y + 10.0f, 3u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta2, "ok", 2u));
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, ab.x + 12.0f, ab.y + 10.0f, 0u, 0.0f, ++ts);
        ta_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, ++ts);
        ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(ta2), &si));
        LNV_CHECK(si.text_sel_start <= 2u && si.text_sel_end <= 2u);
        LNV_CHECK(strlen(clip.text) <= 2u);
        LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta2));
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== PR 3 (T5-UI-06 + PR H): TableView, TreeView, PropertyGrid, RichText, SpinBox ========= */

typedef struct Pr3ListModel_ {
    LnvListModel base;
    uint32_t count;
    uint32_t *keys;
    bool fail_subscribe;
    LnvListModelChangedFn sub_fn;
    void *sub_user;
    uint64_t next_tok;
    uint32_t sub_calls;
    uint32_t unsub_calls;
} Pr3ListModel_;

static uint32_t pr3_lm_count_(const LnvListModel *m) { return ((const Pr3ListModel_ *)m)->count; }

static uint64_t pr3_lm_key_(const LnvListModel *m, uint32_t idx)
{
    const Pr3ListModel_ *lm = (const Pr3ListModel_ *)m;
    if (lm->keys != NULL && idx < lm->count) return (uint64_t)lm->keys[idx];
    return (uint64_t)idx + 1ull;
}

static uint32_t pr3_lm_idx_of_key_(const LnvListModel *m, uint64_t key)
{
    const Pr3ListModel_ *lm = (const Pr3ListModel_ *)m;
    uint32_t i;
    if (lm->keys == NULL) {
        return (key > 0ull && key <= (uint64_t)lm->count) ? (uint32_t)(key - 1ull) : LNV_LIST_NO_INDEX;
    }
    for (i = 0u; i < lm->count; ++i) {
        if ((uint64_t)lm->keys[i] == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult pr3_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Pr3ListModel_ *lm = (Pr3ListModel_ *)m;
    lm->sub_calls++;
    if (lm->fail_subscribe) return LNV_ERR_OUT_OF_MEMORY;
    lm->sub_fn = fn;
    lm->sub_user = user;
    if (out_tok != NULL) *out_tok = ++lm->next_tok;
    return LNV_OK;
}

static void pr3_lm_unsub_(LnvListModel *m, uint64_t tok)
{
    Pr3ListModel_ *lm = (Pr3ListModel_ *)m;
    LNV_UNUSED(tok);
    lm->unsub_calls++;
    lm->sub_fn = NULL;
    lm->sub_user = NULL;
}

static const LnvListModelVtbl g_pr3_lm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    pr3_lm_count_, pr3_lm_key_, NULL, pr3_lm_idx_of_key_, pr3_lm_sub_, pr3_lm_unsub_,
};

static void test_pro_pr3_table_view_prH_and_focus(void)
{
    ProFx_ f;
    LnvNode tv = {0u};
    LnvTableColumnDesc cols[3], bad_cols[2];
    Pr3ListModel_ m1, m2;
    uint32_t keys1[5] = {10u, 20u, 30u, 40u, 50u};
    uint32_t sel_rows[8];
    uint32_t sel_total = 0u;
    uint64_t ep = 0ull, ep2 = 0ull;
    bool committed = false;
    LnvRect wb;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(240.0f)));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);

    cols[0] = lnv_table_column_desc_default(); cols[0].column_id = 1u; cols[0].title_utf8 = "ID"; cols[0].width_dip = 100.0f; cols[0].sortable = true;
    cols[1] = lnv_table_column_desc_default(); cols[1].column_id = 2u; cols[1].title_utf8 = "Name"; cols[1].width_dip = 120.0f; cols[1].sortable = true;
    cols[2] = lnv_table_column_desc_default(); cols[2].column_id = 3u; cols[2].title_utf8 = "Val"; cols[2].width_dip = 100.0f; cols[2].sortable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 3u));

    /* 33#16: duplicate column_id and max < min must be rejected atomically. */
    bad_cols[0] = cols[0];
    bad_cols[1] = cols[0];
    LNV_CHECK_EQ_INT(lnv_table_view_set_columns(f.ui, tv, bad_cols, 2u), LNV_ERR_INVALID_ARGUMENT);
    bad_cols[1] = cols[1];
    bad_cols[1].min_width_dip = 100.0f;
    bad_cols[1].max_width_dip = 50.0f;
    LNV_CHECK_EQ_INT(lnv_table_view_set_columns(f.ui, tv, bad_cols, 2u), LNV_ERR_INVALID_ARGUMENT);

    memset(&m1, 0, sizeof(m1)); m1.base.vtbl = &g_pr3_lm_vtbl_; m1.count = 5u; m1.keys = keys1;
    memset(&m2, 0, sizeof(m2)); m2.base.vtbl = &g_pr3_lm_vtbl_; m2.count = 3u; m2.fail_subscribe = true;
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &m1.base));

    /* 33#13(a): REMOVE when nothing is selected must NOT select the last row. */
    {
        LnvListChange chg;
        memset(&chg, 0, sizeof(chg));
        chg.kind = LNV_LIST_CHANGE_REMOVE;
        chg.index = 4u;
        chg.count = 1u;
        m1.count = 4u;
        m1.sub_fn(m1.sub_user, &chg);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 8u, &sel_total));
        LNV_CHECK_EQ_U64(sel_total, 0u);
        m1.count = 5u;
    }

    /* 39#11: invalid row index must NOT wipe existing selection. */
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tv, 1u, true));
    LNV_CHECK_EQ_INT(lnv_table_view_set_selected_row(f.ui, tv, 9999u, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 8u, &sel_total));
    LNV_CHECK_EQ_U64(sel_total, 1u);
    if (sel_total == 1u) LNV_CHECK_EQ_U64(sel_rows[0], 1u);

    /* 39#12: failing subscribe on new model must preserve old model & selection. */
    LNV_CHECK_EQ_INT(lnv_table_view_set_model(f.ui, tv, &m2.base), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 8u, &sel_total));
    LNV_CHECK_EQ_U64(sel_total, 1u);
    if (sel_total == 1u) LNV_CHECK_EQ_U64(sel_rows[0], 1u);

    /* 33#12: commit_sort rejects wrong column/dir and duplicate commit. */
    LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tv, 1u, LNV_SORT_ASC, &ep));
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep, 999u, LNV_SORT_DESC, &committed));
    LNV_CHECK(!committed);
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep, 1u, LNV_SORT_ASC, &committed));
    LNV_CHECK(committed);
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep, 1u, LNV_SORT_ASC, &committed));
    LNV_CHECK(!committed);

    /* 33#11: set_model and set_columns invalidate pending sort_epoch. */
    LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tv, 2u, LNV_SORT_DESC, &ep2));
    m2.fail_subscribe = false;
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &m2.base));
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep2, 2u, LNV_SORT_DESC, &committed));
    LNV_CHECK(!committed);
    LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tv, 1u, LNV_SORT_ASC, &ep2));
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tv, ep2, 1u, LNV_SORT_ASC, &committed));
    LNV_CHECK(!committed);

    /* 33#15 & 33#25: out-of-bounds POINTER_DOWN ignored; clicking valid row focuses TableView. */
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &m1.base));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SELECTION_MODE, 2u));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    wb = lnv_ui_get_node_(f.ui, tv)->layout.bounds;
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 9999.0f, wb.y + 40.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 9999.0f, wb.y + 40.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 8u, &sel_total));
    LNV_CHECK_EQ_U64(sel_total, 0u);

    /* Click row 0 -> TableView gains focus. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 40.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 40.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(lnv_ui_focused(f.ui).id == tv.id);

    /* 33#15: huge scrollOffset must not crash or trigger UB; NaN scrollOffset rejected by property layer. */
    LNV_CHECK_OK(pro_set_scroll_(f.ui, tv, 0.0f, 1e12f));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_EQ_INT(pro_set_scroll_(f.ui, tv, 0.0f, (float)NAN), LNV_ERR_INVALID_ARGUMENT);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);

    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr3TreeModel_ {
    LnvTreeModel base;
    uint32_t root_count;
    bool fail_subscribe;
    bool deep_chain;
    uint64_t next_tok;
} Pr3TreeModel_;

static uint32_t pr3_tm_child_count_(const LnvTreeModel *m, uint64_t pid)
{
    const Pr3TreeModel_ *tm = (const Pr3TreeModel_ *)m;
    if (tm->deep_chain) return 1u;
    if (pid == LNV_TREE_ROOT_ID) return tm->root_count;
    if (pid >= 1ull && pid <= (uint64_t)tm->root_count) return 2u;
    return 0u;
}

static uint64_t pr3_tm_child_id_(const LnvTreeModel *m, uint64_t pid, uint32_t idx)
{
    const Pr3TreeModel_ *tm = (const Pr3TreeModel_ *)m;
    if (tm->deep_chain) return pid + 1ull;
    if (pid == LNV_TREE_ROOT_ID) return (uint64_t)idx + 1ull;
    return pid * 100ull + (uint64_t)idx + 1ull;
}

static LnvResult pr3_tm_sub_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Pr3TreeModel_ *tm = (Pr3TreeModel_ *)m;
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    if (tm->fail_subscribe) return LNV_ERR_OUT_OF_MEMORY;
    if (out_tok != NULL) *out_tok = ++tm->next_tok;
    return LNV_OK;
}

static void pr3_tm_unsub_(LnvTreeModel *m, uint64_t tok) { LNV_UNUSED(m); LNV_UNUSED(tok); }

static const LnvTreeModelVtbl g_pr3_tm_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl),
    pr3_tm_child_count_, pr3_tm_child_id_, NULL, NULL, pr3_tm_sub_, pr3_tm_unsub_,
};

typedef struct Pr3TvCollapseBind_ {
    LnvUi *ui;
    LnvNode tv;
    uint32_t binds;
    bool did_collapse;
} Pr3TvCollapseBind_;

static LnvResult pr3_tv_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    LNV_UNUSED(vt);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}

static void pr3_tv_bind_collapse_(LnvUi *ui, LnvNode item, const LnvTreeModel *m,
                                  uint64_t node_id, uint32_t depth, bool exp, bool has_k, void *user)
{
    Pr3TvCollapseBind_ *cb = (Pr3TvCollapseBind_ *)user;
    LNV_UNUSED(item); LNV_UNUSED(m); LNV_UNUSED(depth); LNV_UNUSED(exp); LNV_UNUSED(has_k);
    cb->binds++;
    if (!cb->did_collapse && node_id == 1ull) {
        cb->did_collapse = true;
        (void)lnv_tree_view_collapse(ui, cb->tv, 1ull);
    }
}

static void test_pro_pr3_tree_view_prH_and_semantics(void)
{
    ProFx_ f;
    LnvNode tv = {0u};
    Pr3TreeModel_ tm1, tm2, deep;
    Pr3TvCollapseBind_ cb;
    LnvTreeViewDelegate del;
    bool exp = false;
    uint32_t vis = 0u, sel_tot = 0u;
    uint64_t sel_ids[8];
    LnvSemanticId kids[16];
    uint32_t n_kids = 0u;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SELECTION_MODE, 2u));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);

    memset(&tm1, 0, sizeof(tm1)); tm1.base.vtbl = &g_pr3_tm_vtbl_; tm1.root_count = 4u;
    memset(&tm2, 0, sizeof(tm2)); tm2.base.vtbl = &g_pr3_tm_vtbl_; tm2.root_count = 2u; tm2.fail_subscribe = true;
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm1.base));

    /* 33#26 & 39#12: failing subscribe returns error and keeps tm1 (4 rows). */
    LNV_CHECK_EQ_INT(lnv_tree_view_set_model(f.ui, tv, &tm2.base), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
    LNV_CHECK_EQ_U64(vis, 4u);

    /* 33#27 & 39#10: expand past LNV_TREE_MAX_DEPTH fails and leaves is_expanded == false. */
    {
        uint64_t d;
        memset(&deep, 0, sizeof(deep)); deep.base.vtbl = &g_pr3_tm_vtbl_; deep.deep_chain = true;
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &deep.base));
        for (d = 1ull; d < (uint64_t)LNV_TREE_MAX_DEPTH; ++d) {
            LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, d));
        }
        LNV_CHECK_EQ_INT(lnv_tree_view_expand(f.ui, tv, (uint64_t)LNV_TREE_MAX_DEPTH), LNV_ERR_INVALID_DATA);
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, tv, (uint64_t)LNV_TREE_MAX_DEPTH, &exp));
        LNV_CHECK(!exp);
    }

    /* 33#14: collapse inside bind_item must bump struct_version and stop stale arrange pass. */
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm1.base));
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, 1ull)); /* 4 roots + 2 children = 6 rows */
    memset(&cb, 0, sizeof(cb)); cb.ui = f.ui; cb.tv = tv;
    del = lnv_tree_view_delegate_default();
    del.create_item = pr3_tv_create_;
    del.bind_item = pr3_tv_bind_collapse_;
    del.user = &cb;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(cb.did_collapse);
    LNV_CHECK_EQ_U64(cb.binds, 1u);

    /* 33#25: Home / End / Shift+Down / virtual LNV_ROLE_TREE_ITEM semantics. */
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, 1ull));
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    n_kids = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(tv), kids, 16u);
    LNV_CHECK(n_kids >= 6u);
    if (n_kids >= 2u) {
        LnvSemanticInfo s0 = lnv_semantic_info_init(), s1 = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &s0));
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[1], &s1));
        LNV_CHECK_EQ_U64(s0.base.role, LNV_ROLE_TREE_ITEM);
        LNV_CHECK_EQ_U64(s0.level, 1u);
        LNV_CHECK((s0.base.states & LNV_SEM_STATE_EXPANDED) != 0u);
        LNV_CHECK_EQ_U64(s1.base.role, LNV_ROLE_TREE_ITEM);
        LNV_CHECK_EQ_U64(s1.level, 2u);
    }

    ta_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, sel_ids, 8u, &sel_tot));
    LNV_CHECK_EQ_U64(sel_tot, 1u);
    if (sel_tot == 1u) LNV_CHECK_EQ_U64(sel_ids[0], 4ull);

    ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_DOWN, LNV_MOD_SHIFT, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, sel_ids, 8u, &sel_tot));
    LNV_CHECK_EQ_U64(sel_tot, 2u);

    /* KI-284: TreeView registered BEFORE ListView must not fail ListView default itemExtent=0.0. */
    {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui2 = NULL;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui2) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui2, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
        LNV_CHECK_OK(lnv_ui_register_widget_tree_view(ui2));
        LNV_CHECK_OK(lnv_ui_register_widget_list_view(ui2));
        lnv_ui_destroy(ui2);
        lnv_context_destroy(ctx);
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr3PgSrc_ {
    LnvPropertySource base;
    bool fail_describe;
    float gain;
    int32_t mode;
    uint32_t set_calls;
} Pr3PgSrc_;

static const char *const g_pr3_pg_modes_[] = {"Low", "High"};
static uint32_t pr3_pg_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 4u; }

static LnvResult pr3_pg_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    const Pr3PgSrc_ *ps = (const Pr3PgSrc_ *)s;
    if (ps->fail_describe && idx == 1u) return LNV_ERR_INVALID_DATA;
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = (idx < 2u) ? "Audio" : "Video";
    out->name_utf8 = (idx == 0u) ? "gain" : (idx == 1u) ? "mode" : (idx == 2u) ? "width" : "title";
    if (idx == 0u) { out->type = LNV_VALUE_FLOAT; out->min_value = 0.0f; out->max_value = 10.0f; out->step = 0.5f; }
    else if (idx == 1u) { out->type = LNV_VALUE_ENUM; out->enum_names = g_pr3_pg_modes_; out->enum_count = 2u; }
    else if (idx == 2u) { out->type = LNV_VALUE_INT32; out->min_value = 1.0f; out->max_value = 100.0f; }
    else { out->type = LNV_VALUE_STRING; }
    return LNV_OK;
}

static LnvResult pr3_pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const Pr3PgSrc_ *ps = (const Pr3PgSrc_ *)s;
    memset(out, 0, sizeof(*out));
    if (id == 1u) { out->type = LNV_VALUE_FLOAT; out->u.f = ps->gain; return LNV_OK; }
    if (id == 2u) { out->type = LNV_VALUE_ENUM; out->u.bits = (uint32_t)ps->mode; return LNV_OK; }
    if (id == 3u) { out->type = LNV_VALUE_INT32; out->u.i = 10; return LNV_OK; }
    if (id == 4u) { out->type = LNV_VALUE_STRING; out->u.str.ptr = "ok"; out->u.str.len = 2u; return LNV_OK; }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult pr3_pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    Pr3PgSrc_ *ps = (Pr3PgSrc_ *)s;
    ps->set_calls++;
    if (id == 1u) ps->gain = v->u.f;
    if (id == 2u) ps->mode = (int32_t)v->u.bits;
    return LNV_OK;
}

static const LnvPropertySourceVtbl g_pr3_pg_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    pr3_pg_count_, pr3_pg_desc_, pr3_pg_get_, pr3_pg_set_,
};

static void test_pro_pr3_property_grid_prH_and_nav(void)
{
    ProFx_ f;
    LnvNode pg = {0u};
    Pr3PgSrc_ s1, s2;
    LnvValue v;
    uint32_t vis = 0u;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 24.0f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, pg) == LNV_OK);

    memset(&s1, 0, sizeof(s1)); s1.base.vtbl = &g_pr3_pg_vtbl_; s1.gain = 2.0f;
    memset(&s2, 0, sizeof(s2)); s2.base.vtbl = &g_pr3_pg_vtbl_; s2.fail_describe = true;
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &s1.base));
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK_EQ_U64(vis, 6u);

    /* 33#9: set_value validates type, finiteness, range, and enum_count. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT; v.u.f = 999.0f;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(f.ui, pg, 1u, &v), LNV_ERR_INVALID_ARGUMENT);
    v.u.f = (float)NAN;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(f.ui, pg, 1u, &v), LNV_ERR_INVALID_ARGUMENT);
    v.type = LNV_VALUE_INT32; v.u.i = 5;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(f.ui, pg, 1u, &v), LNV_ERR_INVALID_ARGUMENT);
    v.type = LNV_VALUE_ENUM; v.u.bits = 5u;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(f.ui, pg, 2u, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(s1.set_calls, 0u);

    /* 39#13: failing set_source keeps previous source & rows intact. */
    LNV_CHECK_EQ_INT(lnv_property_grid_set_source(f.ui, pg, &s2.base), LNV_ERR_INVALID_DATA);
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK_EQ_U64(vis, 6u);
    v.type = LNV_VALUE_FLOAT; v.u.f = 3.0f;
    LNV_CHECK_OK(lnv_property_grid_set_value(f.ui, pg, 1u, &v));
    LNV_CHECK_EQ_U64(s1.set_calls, 1u);

    /* 33#25: Left collapses group header; Right expands it; End scrolls into view. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, pg, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_LEFT, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK_EQ_U64(vis, 4u);
    ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
    LNV_CHECK_EQ_U64(vis, 6u);

    ta_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    {
        LnvValue sv;
        LNV_CHECK_OK(lnv_node_get(f.ui, pg, LNV_PROP_SCROLL_OFFSET, &sv));
        LNV_CHECK(sv.type == LNV_VALUE_POINT && sv.u.vec2.y > 0.0f);
    }

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_pr3_rich_text_prH_and_nolink_copy(void)
{
    ProFx_ f;
    RtTestHost_ host_data;
    LnvUiHostServices host;
    LnvNode col = {0u}, b1 = {0u}, rt = {0u}, b2 = {0u};
    LnvRichTextSpan sp[2];
    LnvRect wb;
    LnvMeasureResult m1, m2;
    uint32_t us = 0u, ue = 0u;
    int64_t ts = 16;

    memset(&host_data, 0, sizeof(host_data));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &host_data;
    host.set_clipboard_text = rt_test_set_clipboard_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, true));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &b2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, col));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, b1));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, rt));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, b2));

    memset(sp, 0, sizeof(sp));
    sp[0].text_utf8 = "Line1\nLine2\xE4\xB8\xAD";
    sp[0].text_len = (uint32_t)strlen(sp[0].text_utf8);
    sp[0].font_scale = 1.0f;
    sp[1].text_utf8 = "";
    sp[1].text_len = 0u;
    sp[1].link_id = 777u; /* empty link (33#30(e)) */
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, sp, 2u));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);

    /* 33#30(e): empty link must NOT expose a virtual child. */
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(rt), NULL, 0u), 0u);

    /* 33#30(f): sem_unit_range_ checks UTF-8 boundary and splits logical paragraphs. */
    LNV_CHECK_EQ_INT(lnv_ui_semantic_text_unit_range(f.ui, lnv_semantic_id_node(rt), 1u, 12u, &us, &ue),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, lnv_semantic_id_node(rt), 1u, 0u, &us, &ue));
    LNV_CHECK_EQ_U64(us, 0u);
    LNV_CHECK_EQ_U64(ue, 6u);

    /* 33#20: changing fontSize invalidates RichText layout cache. */
    LNV_CHECK_OK(lnv_node_set_float(f.ui, rt, LNV_PROP_FONT_SIZE, 12.0f));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    m1.size = lnv_vec2(lnv_ui_get_node_(f.ui, rt)->layout.bounds.w,
                       lnv_ui_get_node_(f.ui, rt)->layout.bounds.h);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, rt, LNV_PROP_FONT_SIZE, 36.0f));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    m2.size = lnv_vec2(lnv_ui_get_node_(f.ui, rt)->layout.bounds.w,
                       lnv_ui_get_node_(f.ui, rt)->layout.bounds.h);
    LNV_CHECK(m2.size.y > m1.size.y * 1.5f);

    LNV_CHECK_OK(lnv_node_set_length(f.ui, b1, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b1, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b2, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b2, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);

    /* KI-281 / 33#25: non-link RichText stays OUT of Tab order, yet mouse click focuses it for Ctrl+C copy! */
    LNV_CHECK_OK(lnv_node_focus(f.ui, b1, LNV_FOCUS_TAB));
    LNV_CHECK(lnv_ui_move_focus(f.ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_ui_focused(f.ui).id == b2.id);

    wb = lnv_ui_get_node_(f.ui, rt)->layout.bounds;
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 2.0f, wb.y + 8.0f, 1u, 0.0f, ++ts);
    /* 33#30(d): secondary pointer UP must NOT cancel primary drag. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 12.0f, wb.y + 8.0f, 9u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, wb.x + 40.0f, wb.y + 8.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 40.0f, wb.y + 8.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(lnv_ui_focused(f.ui).id == rt.id);
    ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ta_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(strcmp(host_data.clipboard, "Line1\nLine2\xE4\xB8\xAD") == 0);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr3SbSpy_ {
    uint32_t changes;
    uint32_t commits;
} Pr3SbSpy_;

static void pr3_sb_chg_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    ((Pr3SbSpy_ *)user)->changes++;
}

static void pr3_sb_cmt_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    ((Pr3SbSpy_ *)user)->commits++;
}

static void test_pro_pr3_spin_box_prH(void)
{
    ProFx_ f;
    LnvNode sb = {0u};
    Pr3SbSpy_ spy;
    double val = 0.0;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
    memset(&spy, 0, sizeof(spy));
    LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_CHANGE, 0u, pr3_sb_chg_, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_VALUE_COMMITTED, 0u, pr3_sb_cmt_, &spy, NULL));
    LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);

    /* 33#21: tiny step <= 1e-12 with decimals=15 must still fire CHANGE and VALUE_COMMITTED. */
    LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb, 0.0, 1.0, 1e-14, 15));
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 0.0));
    ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_EQ_U64(spy.changes, 1u);
    LNV_CHECK_EQ_U64(spy.commits, 1u);

    /* 33#22: huge values must NOT overflow to +Inf and snap to max. */
    LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb, 0.0, 1e300, 1e295, 15));
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 0.0));
    ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
    LNV_CHECK(val > 0.0 && val < 1e296);

    /* 33#31: Esc cancels edit restoring original value; Backspace removes full UTF-8 char. */
    LNV_CHECK_OK(lnv_spin_box_set_range(f.ui, sb, 0.0, 100.0, 1.0, 0));
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 42.0));
    ta_push_text_(f.ui, "99", ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
    LNV_CHECK(val == 42.0);

    ta_push_text_(f.ui, "7\xEF\xBC\x91", ++ts); /* '7' + full-width '1' (3 UTF-8 bytes) */
    ta_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
    LNV_CHECK(val == 7.0);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr3ColSpy_ {
    uint32_t col_changes;
    uint32_t sort_reqs;
    uint32_t last_sort_col;
    LnvSortDirection last_sort_dir;
} Pr3ColSpy_;

static void pr3_on_col_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    ((Pr3ColSpy_ *)user)->col_changes++;
}

static void pr3_on_sort_req_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Pr3ColSpy_ *s = (Pr3ColSpy_ *)user;
    LNV_UNUSED(ui);
    s->sort_reqs++;
    if (ev != NULL && ev->args != NULL) {
        const LnvTableSortRequestArgs *a = (const LnvTableSortRequestArgs *)ev->args;
        s->last_sort_col = a->column_id;
        s->last_sort_dir = a->direction;
    }
}

static int pr3_dummy_cmp_(uint32_t a, uint32_t b, void *user)
{
    LNV_UNUSED(user);
    return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static void pr3_dummy_done_(void *user, LnvResult status, uint64_t ep)
{
    LNV_UNUSED(user); LNV_UNUSED(status); LNV_UNUSED(ep);
}

static void test_pro_pr3_table_view_e2e_columns_and_multiselect(void)
{
    ProFx_ f;
    LnvNode tv = {0u};
    LnvTableColumnDesc cols[3];
    LnvTableColumnState st_in[3], st_out[4];
    uint32_t tot = 0u, sel_rows[16], sel_tot = 0u;
    Pr3ListModel_ m;
    uint32_t keys[12] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u};
    Pr3ColSpy_ spy;
    LnvRect wb;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SELECTION_MODE, 2u));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);

    memset(&spy, 0, sizeof(spy));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_COLUMN_STATE_CHANGE, 0u, pr3_on_col_change_, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_SORT_REQUEST, 0u, pr3_on_sort_req_, &spy, NULL));

    cols[0] = lnv_table_column_desc_default(); cols[0].column_id = 10u; cols[0].title_utf8 = "ID"; cols[0].width_dip = 100.0f; cols[0].sortable = true;
    cols[1] = lnv_table_column_desc_default(); cols[1].column_id = 20u; cols[1].title_utf8 = "Name"; cols[1].width_dip = 120.0f; cols[1].sortable = true;
    cols[2] = lnv_table_column_desc_default(); cols[2].column_id = 30u; cols[2].title_utf8 = "Size"; cols[2].width_dip = 100.0f; cols[2].sortable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 3u));

    memset(&m, 0, sizeof(m)); m.base.vtbl = &g_pr3_lm_vtbl_; m.count = 12u; m.keys = keys;
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &m.base));

    /* 33#28: async sort count cap. */
    {
        LnvJobPool *pool = NULL;
        LnvJobPoolDesc pd = lnv_job_pool_desc_default();
        uint32_t dummy = 0u;
        pd.thread_count = 1u;
        LNV_REQUIRE(lnv_job_pool_create(&pd, &pool) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_table_sort_index_async(lnv_job_pool_executor(pool), NULL, NULL,
                                                    &dummy, &dummy, LNV_LIST_MAX_ITEMS + 1u,
                                                    pr3_dummy_cmp_, NULL, NULL, 0ull, pr3_dummy_done_, NULL),
                         LNV_ERR_LIMIT_EXCEEDED);
        lnv_job_pool_destroy(pool);
    }

    /* RFC-0023 §11: set/get column states (ignores unknown, appends omitted in original order, atomic error). */
    st_in[0] = lnv_table_column_state_default(); st_in[0].column_id = 999u; st_in[0].width_dip = 50.0f; /* unknown */
    st_in[1] = lnv_table_column_state_default(); st_in[1].column_id = 30u; st_in[1].width_dip = 140.0f;
    LNV_CHECK_OK(lnv_table_view_set_column_states(f.ui, tv, st_in, 2u));
    LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, st_out, 4u, &tot));
    LNV_CHECK_EQ_U64(tot, 3u);
    LNV_CHECK_EQ_U64(st_out[0].column_id, 30u);
    LNV_CHECK_EQ_U64(st_out[1].column_id, 10u);
    LNV_CHECK_EQ_U64(st_out[2].column_id, 20u);
    LNV_CHECK(st_out[0].width_dip == 140.0f);

    /* Non-finite width fails atomically without altering existing state. */
    st_in[0] = lnv_table_column_state_default(); st_in[0].column_id = 20u; st_in[0].width_dip = (float)NAN;
    LNV_CHECK_EQ_INT(lnv_table_view_set_column_states(f.ui, tv, st_in, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, st_out, 4u, &tot));
    LNV_CHECK_EQ_U64(st_out[0].column_id, 30u);

    /* Restore canonical order 10, 20, 30. */
    st_in[0] = lnv_table_column_state_default(); st_in[0].column_id = 10u; st_in[0].width_dip = 100.0f; st_in[0].hidden = false;
    st_in[1] = lnv_table_column_state_default(); st_in[1].column_id = 20u; st_in[1].width_dip = 120.0f; st_in[1].hidden = false;
    st_in[2] = lnv_table_column_state_default(); st_in[2].column_id = 30u; st_in[2].width_dip = 100.0f; st_in[2].hidden = false;
    LNV_CHECK_OK(lnv_table_view_set_column_states(f.ui, tv, st_in, 3u));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);

    /* Keyboard E2E: Alt+Right moves col 10 -> after col 20; Shift+Right widens col 10; Space sorts col 10. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_TAB));
    ta_push_key_(f.ui, LNV_KEY_RIGHT, LNV_MOD_ALT, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, st_out, 4u, &tot));
    LNV_CHECK_EQ_U64(st_out[0].column_id, 20u);
    LNV_CHECK_EQ_U64(st_out[1].column_id, 10u);
    LNV_CHECK(spy.col_changes >= 1u);

    ta_push_key_(f.ui, LNV_KEY_RIGHT, LNV_MOD_SHIFT, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, st_out, 4u, &tot));
    LNV_CHECK(st_out[1].width_dip > 100.0f);

    ta_push_key_(f.ui, LNV_KEY_SPACE, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(spy.sort_reqs == 1u && spy.last_sort_col == 10u && spy.last_sort_dir == LNV_SORT_ASC);

    /* Keyboard multi-select + scroll: Home, Shift+Down x2 => 3 rows; End scrolls down. */
    ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_DOWN, LNV_MOD_SHIFT, ++ts);
    ta_push_key_(f.ui, LNV_KEY_DOWN, LNV_MOD_SHIFT, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 16u, &sel_tot));
    LNV_CHECK_EQ_U64(sel_tot, 3u);

    /* 33#13(b)/(c): multi-select overwrite primary downgrades old; RESET removes dead keys. */
    {
        LnvListChange chg;
        uint32_t new_keys[2] = {2u, 99u};
        LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tv, 1u, false)); /* key 2 becomes primary */
        m.keys = new_keys;
        m.count = 2u;
        memset(&chg, 0, sizeof(chg));
        chg.kind = LNV_LIST_CHANGE_RESET;
        m.sub_fn(m.sub_user, &chg);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 16u, &sel_tot));
        LNV_CHECK_EQ_U64(sel_tot, 1u); /* dead keys 1 & 3 purged */
        if (sel_tot == 1u) LNV_CHECK_EQ_U64(sel_rows[0], 0u);
        m.keys = keys;
        m.count = 12u;
        m.sub_fn(m.sub_user, &chg);
    }

    /* Mouse E2E: drag col header 0 (id=20) right over col 2 (id=30) to reorder. */
    wb = lnv_ui_get_node_(f.ui, tv)->layout.bounds;
    {
        uint32_t before_cc = spy.col_changes;
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 50.0f, wb.y + 14.0f, 1u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, wb.x + 280.0f, wb.y + 14.0f, 1u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 280.0f, wb.y + 14.0f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
        LNV_CHECK(spy.col_changes > before_cc);
        LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, st_out, 4u, &tot));
        LNV_CHECK_EQ_U64(st_out[2].column_id, 20u);
    }

    /* Mouse E2E: right-click header opens column visibility menu; click first item hides col 10. */
    {
        uint32_t before_cc = spy.col_changes;
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_RIGHT, wb.x + 50.0f, wb.y + 14.0f, 2u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_RIGHT, wb.x + 50.0f, wb.y + 14.0f, 2u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
        LNV_REQUIRE(f.ui->popups.count >= 1u);
        {
            LnvNode pop_root = ((const LnvUiPopupEntry_ *)f.ui->popups.data)[0].content;
            LnvNode first_item = lnv_ui_get_node_(f.ui, pop_root)->first_child;
            LnvRect ib;
            if (lnv_ui_get_node_(f.ui, first_item)->widget_id == LNV_WIDGET_COLUMN) {
                first_item = lnv_ui_get_node_(f.ui, first_item)->first_child;
            }
            ib = lnv_node_window_bounds(f.ui, first_item);
            ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, ib.x + 8.0f, ib.y + ib.h * 0.5f, 3u, 0.0f, ++ts);
            ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, ib.x + 8.0f, ib.y + ib.h * 0.5f, 3u, 0.0f, ++ts);
            ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
            LNV_CHECK(spy.col_changes > before_cc);
            LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, st_out, 4u, &tot));
            LNV_CHECK(st_out[0].hidden);
        }
    }

    /* Mouse E2E: click row 0, Shift+Click row 2 -> 3 selected, Ctrl+Click row 1 -> 2 selected. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 40.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 40.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN; ev.timestamp_ns = ++ts;
        ev.u.pointer.x = wb.x + 40.0f; ev.u.pointer.y = wb.y + 98.0f; ev.u.pointer.button = LNV_BUTTON_LEFT; ev.u.pointer.mods = LNV_MOD_SHIFT;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP; ev.timestamp_ns = ++ts;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 16u, &sel_tot));
        LNV_CHECK_EQ_U64(sel_tot, 3u);

        ev.type = LNV_EVENT_POINTER_DOWN; ev.timestamp_ns = ++ts;
        ev.u.pointer.y = wb.y + 70.0f; ev.u.pointer.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP; ev.timestamp_ns = ++ts;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 16u, &sel_tot));
        LNV_CHECK_EQ_U64(sel_tot, 2u);
    }

    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr3PgEdSrc_ {
    LnvPropertySource base;
    int32_t count_val;
    float gain;
    LnvColor8 color;
    char label[64];
    uint32_t set_calls;
} Pr3PgEdSrc_;

static uint32_t pr3_pged_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 4u; }

static LnvResult pr3_pged_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = "Inspector";
    if (idx == 0u) {
        out->name_utf8 = "count"; out->type = LNV_VALUE_INT32; out->min_value = 0.0f; out->max_value = 50.0f; out->step = 1.0f;
    } else if (idx == 1u) {
        out->name_utf8 = "gain"; out->type = LNV_VALUE_FLOAT; out->min_value = 0.0f; out->max_value = 10.0f; out->step = 1.0f;
    } else if (idx == 2u) {
        out->name_utf8 = "tint"; out->type = LNV_VALUE_COLOR;
    } else {
        out->name_utf8 = "label"; out->type = LNV_VALUE_STRING;
    }
    return LNV_OK;
}

static LnvResult pr3_pged_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const Pr3PgEdSrc_ *ps = (const Pr3PgEdSrc_ *)s;
    memset(out, 0, sizeof(*out));
    if (id == 1u) { out->type = LNV_VALUE_INT32; out->u.i = ps->count_val; return LNV_OK; }
    if (id == 2u) { out->type = LNV_VALUE_FLOAT; out->u.f = ps->gain; return LNV_OK; }
    if (id == 3u) { out->type = LNV_VALUE_COLOR; out->u.color = ps->color; return LNV_OK; }
    if (id == 4u) { out->type = LNV_VALUE_STRING; out->u.str.ptr = ps->label; out->u.str.len = strlen(ps->label); return LNV_OK; }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult pr3_pged_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    Pr3PgEdSrc_ *ps = (Pr3PgEdSrc_ *)s;
    ps->set_calls++;
    if (id == 1u && v->type == LNV_VALUE_INT32) ps->count_val = v->u.i;
    else if (id == 2u && v->type == LNV_VALUE_FLOAT) ps->gain = v->u.f;
    else if (id == 3u && v->type == LNV_VALUE_COLOR) ps->color = v->u.color;
    else if (id == 4u && v->type == LNV_VALUE_STRING) {
        size_t n = v->u.str.len < sizeof(ps->label) - 1u ? v->u.str.len : sizeof(ps->label) - 1u;
        if (n > 0u) memcpy(ps->label, v->u.str.ptr, n);
        ps->label[n] = '\0';
    }
    return LNV_OK;
}

static const LnvPropertySourceVtbl g_pr3_pged_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    pr3_pged_count_, pr3_pged_desc_, pr3_pged_get_, pr3_pged_set_,
};

static void test_pro_pr3_property_grid_e2e_inline_editors(void)
{
    ProFx_ f;
    LnvNode pg = {0u};
    Pr3PgEdSrc_ src;
    LnvRect wb;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, 0.40f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, pg) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.base.vtbl = &g_pr3_pged_vtbl_;
    src.count_val = 5;
    src.gain = 3.0f;
    src.color = lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu);
    memcpy(src.label, "abc", 4u);
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &src.base));
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    wb = lnv_ui_get_node_(f.ui, pg)->layout.bounds;

    /* 1. INT32 row (row 1): click value column -> SpinBox child (<= 1 child total), Up + Esc restores 5, Up + Enter commits 6. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(lnv_ui_get_node_(f.ui, pg)->child_count == 1u);
    LNV_CHECK(lnv_ui_get_node_(f.ui, lnv_ui_focused(f.ui))->widget_id == LNV_WIDGET_SPIN_BOX);
    ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_EQ_INT(src.count_val, 5);
    LNV_CHECK(lnv_ui_focused(f.ui).id == pg.id);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK_EQ_INT(src.count_val, 6);
    LNV_CHECK(lnv_ui_focused(f.ui).id == pg.id);

    /* 2. Ranged FLOAT row (row 2): Down + Enter -> Slider child (still 1 child total), Right key -> 4.0. */
    ta_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(lnv_ui_get_node_(f.ui, pg)->child_count == 1u);
    LNV_CHECK(lnv_ui_get_node_(f.ui, lnv_ui_focused(f.ui))->widget_id == LNV_WIDGET_SLIDER);
    ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(src.gain == 4.0f);

    /* 3. COLOR row (row 3): TextField child (still 1 child total); invalid hex rejected, valid hex commits. */
    ta_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(lnv_ui_get_node_(f.ui, pg)->child_count == 1u);
    LNV_CHECK(lnv_ui_get_node_(f.ui, lnv_ui_focused(f.ui))->widget_id == LNV_WIDGET_TEXT_FIELD);
    ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ta_push_text_(f.ui, "not-hex", ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(src.color.r == 0x25u && src.color.g == 0x63u && src.color.b == 0xEBu);

    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ta_push_text_(f.ui, "#11AA22FF", ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(src.color.r == 0x11u && src.color.g == 0xAAu && src.color.b == 0x22u && src.color.a == 0xFFu);

    /* 4. STRING row (row 4): Esc cancels without mutation; Enter commits. */
    ta_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ta_push_text_(f.ui, "cancel", ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(strcmp(src.label, "abc") == 0);

    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ta_push_text_(f.ui, "saved", ++ts);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 400.0f, 300.0f, ++ts);
    LNV_CHECK(strcmp(src.label, "saved") == 0);

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr341PgSrc_ {
    LnvPropertySource base;
    char long_str[1024];
    char multi_str[64];
    float plain_float;
    float ranged_float;
    LnvColor8 color;
    int32_t count_val;
    uint32_t set_calls;
} Pr341PgSrc_;

static uint32_t pr341_pg_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 6u; }

static LnvResult pr341_pg_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = "General";
    switch (idx) {
    case 0u: out->name_utf8 = "long_str"; out->type = LNV_VALUE_STRING; break;
    case 1u: out->name_utf8 = "plain_float"; out->type = LNV_VALUE_FLOAT; break;
    case 2u: out->name_utf8 = "ranged_float"; out->type = LNV_VALUE_FLOAT; out->min_value = 0.0f; out->max_value = 1.0f; out->step = 0.1f; break;
    case 3u: out->name_utf8 = "color"; out->type = LNV_VALUE_COLOR; break;
    case 4u: out->name_utf8 = "multi_str"; out->type = LNV_VALUE_STRING; break;
    default: out->name_utf8 = "count"; out->type = LNV_VALUE_INT32; break;
    }
    return LNV_OK;
}

static LnvResult pr341_pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const Pr341PgSrc_ *ps = (const Pr341PgSrc_ *)s;
    memset(out, 0, sizeof(*out));
    switch (id) {
    case 1u: out->type = LNV_VALUE_STRING; out->u.str.ptr = ps->long_str; out->u.str.len = strlen(ps->long_str); return LNV_OK;
    case 2u: out->type = LNV_VALUE_FLOAT; out->u.f = ps->plain_float; return LNV_OK;
    case 3u: out->type = LNV_VALUE_FLOAT; out->u.f = ps->ranged_float; return LNV_OK;
    case 4u: out->type = LNV_VALUE_COLOR; out->u.color = ps->color; return LNV_OK;
    case 5u: out->type = LNV_VALUE_STRING; out->u.str.ptr = ps->multi_str; out->u.str.len = strlen(ps->multi_str); return LNV_OK;
    case 6u: out->type = LNV_VALUE_INT32; out->u.i = ps->count_val; return LNV_OK;
    default: return LNV_ERR_NOT_FOUND;
    }
}

static LnvResult pr341_pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    Pr341PgSrc_ *ps = (Pr341PgSrc_ *)s;
    ps->set_calls++;
    if (id == 1u && v->type == LNV_VALUE_STRING) {
        size_t n = v->u.str.len < sizeof(ps->long_str) - 1u ? v->u.str.len : sizeof(ps->long_str) - 1u;
        if (n > 0u) memcpy(ps->long_str, v->u.str.ptr, n);
        ps->long_str[n] = '\0';
    } else if (id == 2u && v->type == LNV_VALUE_FLOAT) {
        ps->plain_float = v->u.f;
    } else if (id == 3u && v->type == LNV_VALUE_FLOAT) {
        ps->ranged_float = v->u.f;
    } else if (id == 4u && v->type == LNV_VALUE_COLOR) {
        ps->color = v->u.color;
    } else if (id == 5u && v->type == LNV_VALUE_STRING) {
        size_t n = v->u.str.len < sizeof(ps->multi_str) - 1u ? v->u.str.len : sizeof(ps->multi_str) - 1u;
        if (n > 0u) memcpy(ps->multi_str, v->u.str.ptr, n);
        ps->multi_str[n] = '\0';
    } else if (id == 6u && v->type == LNV_VALUE_INT32) {
        ps->count_val = v->u.i;
    }
    return LNV_OK;
}

static const LnvPropertySourceVtbl g_pr341_pg_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    pr341_pg_count_, pr341_pg_desc_, pr341_pg_get_, pr341_pg_set_,
};

static void pr341_ev_count_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*cnt)++;
}

static void test_pro_pr341_review_fixes(void)
{
    ProFx_ f;
    LnvNode outer = {0u}, inner = {0u}, pg = {0u}, other_btn = {0u};
    LnvNode tv = {0u}, tbl = {0u}, rt = {0u};
    Pr341PgSrc_ pg_src;
    Pr3TreeModel_ tm;
    Pr3ListModel_ bm;
    Pr3ColSpy_ spy;
    uint32_t pg_ev_calls = 0u;
    LnvRect wb, ob;
    LnvSemanticInfo si;
    LnvValue pv1, pv2;
    int64_t ts = 16;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    /* Nest controls inside two offset containers (30,20) + (40,25) = (70,45). */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &inner) == LNV_OK);
    memset(&pv1, 0, sizeof(pv1)); pv1.type = LNV_VALUE_THICKNESS; pv1.u.thickness = lnv_thickness(30.0f, 20.0f, 0.0f, 0.0f);
    memset(&pv2, 0, sizeof(pv2)); pv2.type = LNV_VALUE_THICKNESS; pv2.u.thickness = lnv_thickness(40.0f, 25.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &pv1));
    LNV_CHECK_OK(lnv_node_set(f.ui, inner, LNV_PROP_PADDING, &pv2));
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, outer, inner) == LNV_OK);

    /* Item 1 & 2 & select-all & Round-027 no-op open/close on PropertyGrid. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &other_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_NAME_COLUMN_RATIO, 0.40f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_CHECK_OK(lnv_node_on(f.ui, pg, LNV_UI_EVENT_PROPERTY_CHANGE, 0u, pr341_ev_count_cb_, &pg_ev_calls, NULL));
    LNV_REQUIRE(lnv_node_append(f.ui, inner, pg) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, inner, other_btn) == LNV_OK);

    memset(&pg_src, 0, sizeof(pg_src));
    pg_src.base.vtbl = &g_pr341_pg_vtbl_;
    memset(pg_src.long_str, 'x', 600u);
    pg_src.long_str[600] = '\0';
    memcpy(pg_src.multi_str, "line1\nline2", 12u);
    pg_src.plain_float = 1234.5f;
    pg_src.ranged_float = 0.5f;
    pg_src.color = lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu);
    pg_src.count_val = 10;
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &pg_src.base));
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    wb = lnv_node_window_bounds(f.ui, pg);
    LNV_CHECK(wb.x >= 69.0f && wb.y >= 44.0f);

    /* Row 1: 600-byte string -> open selects all 0..600, blur without edit writes nothing & preserves 600 bytes. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 42.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(lnv_ui_focused(f.ui)), &si));
    LNV_CHECK(si.has_text_selection && si.text_sel_start == 0u && si.text_sel_end == 600u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, other_btn, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_EQ_U64(strlen(pg_src.long_str), 600u);
    LNV_CHECK_EQ_U64(pg_src.set_calls, 0u);
    LNV_CHECK_EQ_U64(pg_ev_calls, 0u);

    /* Row 2: float 1234.5f -> open and blur without edit writes nothing. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 70.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 70.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_OK(lnv_node_focus(f.ui, other_btn, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_EQ_U64(pg_src.set_calls, 0u);
    LNV_CHECK_EQ_U64(pg_ev_calls, 0u);

    /* Row 3: Slider 0.5 -> open & Esc immediately writes nothing; open, Right x3 (~0.8), Esc restores 0.5. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 98.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 98.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_EQ_U64(pg_src.set_calls, 0u);
    LNV_CHECK_EQ_U64(pg_ev_calls, 0u);

    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK(fabsf(pg_src.ranged_float - 0.8f) < 1e-4f);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK(fabsf(pg_src.ranged_float - 0.5f) < 1e-6f);

    /* Row 4: color -> open selects all 0..9, blur without edit writes nothing. */
    pg_src.set_calls = 0u; pg_ev_calls = 0u;
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 126.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 126.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(lnv_ui_focused(f.ui)), &si));
    LNV_CHECK(si.has_text_selection && si.text_sel_start == 0u && si.text_sel_end == 9u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, other_btn, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_EQ_U64(pg_src.set_calls, 0u);
    LNV_CHECK_EQ_U64(pg_ev_calls, 0u);

    /* Row 5: multiline string -> click does not open single-line editor and writes nothing. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 154.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 154.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK(lnv_ui_focused(f.ui).id == pg.id);
    LNV_CHECK_EQ_U64(pg_src.set_calls, 0u);
    LNV_CHECK_EQ_U64(pg_ev_calls, 0u);
    LNV_CHECK(strcmp(pg_src.multi_str, "line1\nline2") == 0);

    /* Row 6: SpinBox 10 -> open & Esc immediately writes nothing; open, Up x2, Esc restores 10. */
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 182.0f, 1u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, wb.x + 220.0f, wb.y + 182.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_EQ_U64(pg_src.set_calls, 0u);
    ta_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_UP, 0u, ++ts);
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    LNV_CHECK_EQ_INT(pg_src.count_val, 10);

    /* Item 3: round-trip float formatting and length units. */
    {
        LnvValue v;
        char fbuf[64];
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_FLOAT; v.u.f = 1234.5f;
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "1234.5") == 0);
        v.u.f = 1000000.0f;
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "1000000") == 0);
        v.u.f = 0.0005f;
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "0.0005") == 0);
        v.type = LNV_VALUE_LENGTH; v.u.length = lnv_length(12.5f, LNV_UNIT_DP);
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "12.5 dp") == 0);
        v.u.length = lnv_length(100.0f, LNV_UNIT_PX);
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "100 px") == 0);
        v.u.length = lnv_length(50.0f, LNV_UNIT_PERCENT);
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "50%") == 0);
        v.u.length = lnv_length_auto();
        lnv_wpg_format_value_for_test_(&v, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "auto") == 0);
    }
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, pg, LNV_PROP_VISIBILITY, 2u));

    /* Item 4 & 5: TableView Left/Right moves focused column (skipping hidden, scrolling, RTL) + Ctrl+A 100k rows. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_SELECTION_MODE, 2u));
    LNV_REQUIRE(lnv_node_append(f.ui, inner, tbl) == LNV_OK);
    {
        LnvTableColumnDesc cols[4];
        LnvTableColumnState cstates[4];
        uint32_t ctot = 0u, sel_tot = 0u;
        LnvValue sv;
        memset(&spy, 0, sizeof(spy));
        LNV_CHECK_OK(lnv_node_on(f.ui, tbl, LNV_UI_EVENT_COLUMN_STATE_CHANGE, 0u, pr3_on_col_change_, &spy, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, tbl, LNV_UI_EVENT_SORT_REQUEST, 0u, pr3_on_sort_req_, &spy, NULL));
        cols[0] = lnv_table_column_desc_default(); cols[0].column_id = 1u; cols[0].title_utf8 = "A"; cols[0].width_dip = 100.0f; cols[0].sortable = true;
        cols[1] = lnv_table_column_desc_default(); cols[1].column_id = 2u; cols[1].title_utf8 = "Hidden"; cols[1].width_dip = 100.0f; cols[1].hidden = true; cols[1].sortable = true;
        cols[2] = lnv_table_column_desc_default(); cols[2].column_id = 3u; cols[2].title_utf8 = "B"; cols[2].width_dip = 100.0f; cols[2].sortable = true;
        cols[3] = lnv_table_column_desc_default(); cols[3].column_id = 4u; cols[3].title_utf8 = "C"; cols[3].width_dip = 100.0f; cols[3].sortable = true;
        LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, cols, 4u));
        LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tbl, cstates, 4u, &ctot));
        LNV_CHECK(ctot == 4u && cstates[0].size == sizeof(LnvTableColumnState));
        memset(&bm, 0, sizeof(bm)); bm.base.vtbl = &g_pr3_lm_vtbl_; bm.count = 100000u; bm.keys = NULL;
        LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &bm.base));
        ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tbl, LNV_FOCUS_PROGRAM));
        ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts); /* skips hidden col 2 -> col 3 */
        ta_push_key_(f.ui, LNV_KEY_SPACE, 0u, ++ts);
        ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
        LNV_CHECK_EQ_U64(spy.last_sort_col, 3u);
        ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts); /* moves to col 4 & scrolls right */
        ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
        LNV_CHECK_OK(lnv_node_get(f.ui, tbl, LNV_PROP_SCROLL_OFFSET, &sv));
        LNV_CHECK(sv.type == LNV_VALUE_POINT && sv.u.vec2.x > 0.0f);
        /* RTL: Left advances toward next column (back from col 4 -> col 3 after reset to LTR Right->col4). */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_DIRECTION, 2u));
        ta_push_key_(f.ui, LNV_KEY_RIGHT, 0u, ++ts); /* in RTL, Right moves to previous visible col 3 */
        ta_push_key_(f.ui, LNV_KEY_SPACE, 0u, ++ts);
        ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
        LNV_CHECK_EQ_U64(spy.last_sort_col, 3u);
        /* Ctrl+A selects all 100,000 rows (past old 65,536 cap). */
        ta_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
        ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tbl, NULL, 0u, &sel_tot));
        LNV_CHECK_EQ_U64(sel_tot, 100000u);
        LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
    }
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_VISIBILITY, 2u));

    /* Item 6: TreeView pos_in_set/set_size are sibling-relative (1/3, 1/2, 2/2, 2/3, 3/3). */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_REQUIRE(lnv_node_append(f.ui, inner, tv) == LNV_OK);
    memset(&tm, 0, sizeof(tm)); tm.base.vtbl = &g_pr3_tm_vtbl_; tm.root_count = 3u;
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, 1ull)); /* 2 children under root 1 */
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    {
        LnvSemanticId kids[8];
        uint32_t nk = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(tv), kids, 8u);
        static const uint32_t exp_pos[5] = {1u, 1u, 2u, 2u, 3u};
        static const uint32_t exp_sz[5]  = {3u, 2u, 2u, 3u, 3u};
        uint32_t i;
        LNV_CHECK(nk >= 5u);
        for (i = 0u; i < 5u && i < nk; ++i) {
            LnvSemanticInfo ti = lnv_semantic_info_init();
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[i], &ti));
            LNV_CHECK_EQ_U64(ti.pos_in_set, exp_pos[i]);
            LNV_CHECK_EQ_U64(ti.set_size, exp_sz[i]);
        }
    }
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_VISIBILITY, 2u));

    /* Item 7: RichText nested in two offset containers uses window coords for link bounds, rects & hit test. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, rt, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, rt, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    {
        LnvRichTextSpan sp = {0};
        sp.text_utf8 = "click link";
        sp.text_len = 10u;
        sp.link_id = 7u;
        LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, &sp, 1u));
    }
    LNV_REQUIRE(lnv_node_append(f.ui, inner, rt) == LNV_OK);
    ta_step_frame_(f.ui, 640.0f, 480.0f, ++ts);
    ob = lnv_node_window_bounds(f.ui, rt);
    LNV_CHECK(ob.x >= 69.0f && ob.y >= 44.0f);
    {
        LnvSemanticId kids[4];
        LnvRect rbuf[4];
        uint32_t rtot = 0u, hbyte = 999u;
        LnvSemanticInfo li = lnv_semantic_info_init();
        uint32_t nk = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(rt), kids, 4u);
        LNV_CHECK(nk >= 1u);
        if (nk >= 1u) {
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &li));
            LNV_CHECK(li.bounds_dip.x >= ob.x - 1.0f && li.bounds_dip.y >= ob.y - 1.0f);
        }
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(rt), 0u, 10u, rbuf, 4u, &rtot));
        LNV_CHECK(rtot >= 1u && rbuf[0].x >= ob.x - 1.0f && rbuf[0].y >= ob.y - 1.0f);
        LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, lnv_semantic_id_node(rt),
                                                   lnv_vec2(rbuf[0].x + 1.0f, rbuf[0].y + rbuf[0].h * 0.5f),
                                                   &hbyte));
        LNV_CHECK(hbyte <= 2u);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Pr338AnnRec_ {
    char last[512];
    uint32_t count;
} Pr338AnnRec_;

static void pr338_sem_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    Pr338AnnRec_ *rec = (Pr338AnnRec_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION && events[i].announcement != NULL) {
            size_t n = strlen(events[i].announcement);
            if (n >= sizeof(rec->last)) n = sizeof(rec->last) - 1u;
            memcpy(rec->last, events[i].announcement, n);
            rec->last[n] = '\0';
            rec->count++;
        }
    }
}

/* PR #338 review fixes (TDD): nested window coordinates, ComboBox toggle/blur/border/align,
 * TextArea undo coalescing OOM, and Toast announce title+message. */
static void test_pro_pr338_review_fixes(void)
{
    ProFx_ f;
    TaMockClip_ clip;
    LnvUiHostServices host;
    LnvNode outer = {0u}, inner = {0u}, ta = {0u}, tf = {0u}, rt = {0u}, toast = {0u}, cb = {0u}, btn = {0u};
    LnvValue thv;
    LnvRect wb = {0}, sr = {0};
    uint32_t total = 0u, hit_off = 999u, i;
    int64_t ts = 0;

    memset(&clip, 0, sizeof(clip));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &clip;
    host.set_clipboard_text = ta_mock_set_clip_;
    host.get_clipboard_text = ta_mock_get_clip_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));

    /* Two nested containers offsetting controls to window (290, 180). */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &inner) == LNV_OK);
    memset(&thv, 0, sizeof(thv));
    thv.type = LNV_VALUE_THICKNESS;
    thv.u.thickness = lnv_thickness(200.0f, 120.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &thv));
    thv.u.thickness = lnv_thickness(90.0f, 60.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, inner, LNV_PROP_PADDING, &thv));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, inner));

    /* 1a. TextArea nested at (290, 180): right-click menu, Menu key, sem_rects, sem_hit_test. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "alpha beta", 10u));
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, ta));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    wb = lnv_node_window_bounds(f.ui, ta);
    LNV_CHECK(wb.x >= 289.0f && wb.y >= 179.0f);

    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_RIGHT, wb.x + 12.0f, wb.y + 12.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_REQUIRE(f.ui->popups.count >= 1u);
    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        LnvRect pb = lnv_node_window_bounds(f.ui, pe->content);
        LNV_CHECK(pb.x >= 280.0f && pb.y >= 170.0f);
    }
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);

    ta_push_key_(f.ui, LNV_TE_KEY_MENU, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_REQUIRE(f.ui->popups.count >= 1u);
    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        LnvRect pb = lnv_node_window_bounds(f.ui, pe->content);
        LNV_CHECK(pb.x >= 280.0f && pb.y >= 170.0f);
    }
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);

    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(ta), 0u, 5u, &sr, 1u, &total));
    LNV_CHECK(total >= 1u && sr.x >= 289.0f && sr.y >= 179.0f);
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, lnv_semantic_id_node(ta),
                                               lnv_vec2(wb.x + 8.0f, wb.y + 12.0f), &hit_off));
    LNV_CHECK_EQ_U64(hit_off, 0u);

    /* 5. TextArea undo coalescing OOM must not mutate document without recording undo. */
    {
        char buf[64];
        size_t out_len = 0u;
        int k;
        bool saw_oom = false;
        for (k = 0; k < 8; ++k) {
            LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "0123456789", 10u));
            LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){10u, 10u}));
            LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
            ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
            {
                LnvEvent tev;
                memset(&tev, 0, sizeof(tev));
                tev.type = LNV_EVENT_TEXT_INPUT;
                tev.timestamp_ns = ++ts * LNV_NS_PER_MS;
                tev.u.text.text = "a";
                LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
                ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
                tev.u.text.text = "b";
                tev.timestamp_ns = ++ts * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
                ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);

                f.stats.fail_after = k;
                tev.u.text.text = "c";
                tev.timestamp_ns = ++ts * LNV_NS_PER_MS;
                (void)lnv_ui_push_event(f.ui, &tev);
                ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
                f.stats.fail_after = -1;
            }
            for (i = 0u; i < 8u; ++i) {
                if (lnv_text_area_undo(f.ui, ta) != LNV_OK) break;
            }
            memset(buf, 0, sizeof(buf));
            LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &out_len));
            if (strcmp(buf, "0123456789") != 0) saw_oom = true;
        }
        LNV_CHECK(!saw_oom);
    }

    /* 1b. TextField nested at (290, 180): right-click & Menu key popups. */
    lnv_node_destroy(f.ui, ta);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "hello"));
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, tf));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    wb = lnv_node_window_bounds(f.ui, tf);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_RIGHT, wb.x + 12.0f, wb.y + 12.0f, 1u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_REQUIRE(f.ui->popups.count >= 1u);
    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        LnvRect pb = lnv_node_window_bounds(f.ui, pe->content);
        LNV_CHECK(pb.x >= 280.0f && pb.y >= 170.0f);
    }
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    ta_push_key_(f.ui, LNV_TE_KEY_MENU, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_REQUIRE(f.ui->popups.count >= 1u);
    {
        const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
        LnvRect pb = lnv_node_window_bounds(f.ui, pe->content);
        LNV_CHECK(pb.x >= 280.0f && pb.y >= 170.0f);
    }
    ta_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);

    /* 1c. RichText nested at (290, 180): sem_rects and sem_hit_test in window coords. */
    lnv_node_destroy(f.ui, tf);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, rt, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, rt, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    {
        LnvRichTextSpan sp;
        memset(&sp, 0, sizeof(sp));
        sp.text_utf8 = "alpha beta";
        sp.text_len = 10u;
        LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, &sp, 1u));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, rt));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    wb = lnv_node_window_bounds(f.ui, rt);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(rt), 0u, 5u, &sr, 1u, &total));
    LNV_CHECK(total >= 1u && sr.x >= 289.0f && sr.y >= 179.0f);
    hit_off = 999u;
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, lnv_semantic_id_node(rt),
                                               lnv_vec2(wb.x + 2.0f, wb.y + 8.0f), &hit_off));
    LNV_CHECK_EQ_U64(hit_off, 0u);

    /* 1d & 6. Toast host nested at (290, 180): hover pauses countdown, click closes, announce has title+message. */
    lnv_node_destroy(f.ui, rt);
    {
        Pr338AnnRec_ rec;
        LnvToastDesc td = lnv_toast_desc_default();
        uint64_t tid = 0u;
        LnvRect tb = {0};
        memset(&rec, 0, sizeof(rec));
        LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, pr338_sem_obs_, &rec));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, toast, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, toast, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, inner, toast));
        td.title_utf8 = "Build Done";
        td.message_utf8 = "All clear.";
        td.duration_ms = 200u;
        td.dismissible = true;
        LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &td, &tid));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(strstr(rec.last, "Build Done") != NULL && strstr(rec.last, "All clear.") != NULL);
        tb = lnv_node_window_bounds(f.ui, toast);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 0u, tb.x + tb.w - 80.0f, tb.y + tb.h - 40.0f, 0u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        /* Advance past duration_ms while hovered -> must remain alive. */
        ts += 400;
        ta_step_frame_(f.ui, 900.0f, 600.0f, ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + tb.w - 80.0f, tb.y + tb.h - 40.0f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        /* Click on card closes it immediately (returns NOT_FOUND on dismiss). */
        LNV_CHECK(lnv_toast_host_dismiss(f.ui, toast, tid) == LNV_ERR_NOT_FOUND);
        (void)lnv_ui_set_semantic_observer(f.ui, NULL, NULL);
    }

    /* 2, 3, 4. ComboBox triple-click toggle (1,0,1), FOCUS_LOST closes without commit, no inner border & text aligned. */
    lnv_node_destroy(f.ui, toast);
    {
        static const char *const k_items[] = {"Vulkan", "D3D12", "Metal"};
        LnvRect cbb = {0};
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 3u));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 0));
        LNV_CHECK_OK(lnv_node_append(f.ui, inner, cb));
        LNV_CHECK_OK(lnv_node_append(f.ui, inner, btn));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        cbb = lnv_node_window_bounds(f.ui, cb);

        /* Click 1 -> open */
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, cbb.x + 30.0f, cbb.y + 16.0f, 1u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, cbb.x + 30.0f, cbb.y + 16.0f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));

        /* Check inner ListView has borderThickness == 0 and row text x matches input text x (cbb.x + 6.0f). */
        LNV_REQUIRE(f.ui->popups.count >= 1u);
        {
            const LnvUiPopupEntry_ *pe = (const LnvUiPopupEntry_ *)f.ui->popups.data + (f.ui->popups.count - 1u);
            const LnvUiNode_ *pn = lnv_ui_get_node_(f.ui, pe->content);
            LnvNode lv = pn ? pn->first_child : (LnvNode){0u};
            LnvValue bv;
            LnvRect tx_wb = {0};
            const LnvUiNode_ *lvn = lnv_ui_get_node_(f.ui, lv);
            const LnvUiNode_ *row0 = lvn ? lnv_ui_get_node_(f.ui, lvn->first_child) : NULL;
            LnvNode txt0 = row0 ? row0->first_child : (LnvNode){0u};
            memset(&bv, 0, sizeof(bv));
            LNV_CHECK_OK(lnv_node_get(f.ui, lv, LNV_PROP_BORDER_THICKNESS, &bv));
            LNV_CHECK(bv.type == LNV_VALUE_THICKNESS && bv.u.thickness.left == 0.0f &&
                      bv.u.thickness.top == 0.0f && bv.u.thickness.right == 0.0f && bv.u.thickness.bottom == 0.0f);
            if (txt0.id != 0u) {
                tx_wb = lnv_node_window_bounds(f.ui, txt0);
                LNV_CHECK(fabsf(tx_wb.x - (cbb.x + 6.0f)) <= 1.0f);
            }
        }

        /* Click 2 -> closed */
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, cbb.x + 30.0f, cbb.y + 16.0f, 1u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, cbb.x + 30.0f, cbb.y + 16.0f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));

        /* Click 3 -> open again */
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, cbb.x + 30.0f, cbb.y + 16.0f, 1u, 0.0f, ++ts);
        ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, cbb.x + 30.0f, cbb.y + 16.0f, 1u, 0.0f, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));

        /* Moving focus away closes popup without committing. */
        LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        {
            LnvValue sv;
            memset(&sv, 0, sizeof(sv));
            LNV_CHECK_OK(lnv_node_get(f.ui, cb, LNV_PROP_SELECTED_INDEX, &sv));
            LNV_CHECK_EQ_INT(sv.u.i, 0);
        }
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_ki286_stale_drag_base_oob(void)
{
    ProFx_ f;
    TaMockClip_ clip;
    LnvUiHostServices hs;
    LnvNode tf = {0u}, ta2 = {0u};
    LnvRect tb, ab;
    LnvSemanticInfo si = lnv_semantic_info_init();
    int64_t ts = 16;

    memset(&clip, 0, sizeof(clip));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &clip;
    hs.set_clipboard_text = ta_mock_set_clip_;
    hs.get_clipboard_text = ta_mock_get_clip_;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));

    /* Regression (KI-286): shrinking text while drag_unit=WORD/LINE must not leave stale
     * drag_base_hi > len that causes heap-buffer-overflow on POINTER_MOVE + Ctrl+C. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "alpha beta gamma delta epsilon"));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    tb = lnv_ui_get_node_(f.ui, tf)->layout.bounds;
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, tb.x + 10.0f, tb.y + tb.h * 0.5f, 3u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "hi"));
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, tb.x + 12.0f, tb.y + tb.h * 0.5f, 0u, 0.0f, ++ts);
    ta_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si));
    LNV_CHECK(si.text_sel_start <= 2u && si.text_sel_end <= 2u);
    LNV_CHECK(strlen(clip.text) <= 2u);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta2, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta2, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta2, "one two three four five\nsecond line", 35u));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta2));
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta2, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    ab = lnv_ui_get_node_(f.ui, ta2)->layout.bounds;
    memset(&clip, 0, sizeof(clip));
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, ab.x + 10.0f, ab.y + 10.0f, 3u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta2, "ok", 2u));
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, ab.x + 12.0f, ab.y + 10.0f, 0u, 0.0f, ++ts);
    ta_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, ++ts);
    ta_step_frame_(f.ui, 300.0f, 200.0f, ++ts);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(ta2), &si));
    LNV_CHECK(si.text_sel_start <= 2u && si.text_sel_end <= 2u);
    LNV_CHECK(strlen(clip.text) <= 2u);
    LNV_CHECK_OK(lnv_text_area_verify_for_test_(f.ui, ta2));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ---- PR I regression tests (33#23, 39#12 ComboBox, 39#21, 39#23) ----------------------------- */

typedef struct PrIComboModel_ {
    LnvListModel base;
    uint32_t count;
    LnvResult sub_result;
    uint32_t sub_calls;
    uint32_t unsub_calls;
    uint64_t last_token;
} PrIComboModel_;

static uint32_t prI_cm_count_(const LnvListModel *m) { return ((const PrIComboModel_ *)m)->count; }
static LnvResult prI_cm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    PrIComboModel_ *cm = (PrIComboModel_ *)m;
    LNV_UNUSED(fn); LNV_UNUSED(u);
    cm->sub_calls++;
    if (cm->sub_result != LNV_OK) return cm->sub_result;
    cm->last_token = 42ull + cm->sub_calls;
    if (tok != NULL) *tok = cm->last_token;
    return LNV_OK;
}
static void prI_cm_unsub_(LnvListModel *m, uint64_t tok)
{
    PrIComboModel_ *cm = (PrIComboModel_ *)m;
    if (tok == cm->last_token) cm->unsub_calls++;
}
static const LnvListModelVtbl g_prI_cm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), prI_cm_count_, NULL, NULL, NULL, prI_cm_sub_, prI_cm_unsub_
};

static void test_pro_prI_combo_and_dockspace_fixes(void)
{
    ProFx_ f;
    LnvNode outer, inner, cb, cb2, dock, pa, pb;
    PrIComboModel_ m_old, m_fail, m_huge;
    LnvDockPanelDesc pd;
    LnvRect db;
    uint64_t gen0, gen1;
    int64_t ts = 1000000000LL;
    uint32_t k;

    LNV_REQUIRE(pro_fx_init_(&f));

    /* Mandatory two nested containers with non-zero offsets. */
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        pv.u.thickness = lnv_thickness(30.0f, 20.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_WIDTH, lnv_length_dp(420.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(320.0f)));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_STACK, &inner) == LNV_OK);
        pv.u.thickness = lnv_thickness(40.0f, 30.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, inner, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, outer));
        LNV_CHECK_OK(lnv_node_append(f.ui, outer, inner));
    }

    /* 39#12 (ComboBox): failed subscribe of new model keeps old model subscribed and intact. */
    memset(&m_old, 0, sizeof(m_old));
    m_old.base.vtbl = &g_prI_cm_vtbl_;
    m_old.count = 3u;
    m_old.sub_result = LNV_OK;
    memset(&m_fail, 0, sizeof(m_fail));
    m_fail.base.vtbl = &g_prI_cm_vtbl_;
    m_fail.count = 5u;
    m_fail.sub_result = LNV_ERR_OUT_OF_MEMORY;
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, cb));
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m_old.base, NULL, NULL));
    LNV_CHECK_EQ_U64(m_old.sub_calls, 1u);
    LNV_CHECK_EQ_U64(m_old.unsub_calls, 0u);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 1));
    LNV_CHECK_EQ_INT(lnv_combo_box_set_model(f.ui, cb, &m_fail.base, NULL, NULL), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_U64(m_fail.sub_calls, 1u);
    LNV_CHECK_EQ_U64(m_old.unsub_calls, 0u); /* old model NOT unsubscribed! */
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);

    /* 33#23: Huge LnvListModel::count() >= 0x80000000u must NOT cast to negative int32_t. */
    memset(&m_huge, 0, sizeof(m_huge));
    m_huge.base.vtbl = &g_prI_cm_vtbl_;
    m_huge.count = 0x80000000u;
    m_huge.sub_result = LNV_OK;
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m_huge.base, NULL, NULL));
    LNV_CHECK_EQ_U64(m_old.unsub_calls, 1u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    ta_push_key_(f.ui, LNV_KEY_HOME, 0u, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 0);
    ta_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
    ta_push_key_(f.ui, LNV_KEY_END, 0u, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), INT32_MAX - 1);
    ta_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), INT32_MAX - 1);
    LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, NULL, NULL, NULL));

    /* 39#21: First open popup failing lnv_node_on(POPUP_CLOSED) must clean up popup_node and stay closed. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb2) == LNV_OK);
    {
        const char *const items[2] = {"One", "Two"};
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb2, items, 2u));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, cb2));
    /* Open via semantic action while failing popup_node's listener allocation (countdown 0 or 1..4). */
    {
        int fail_hits = 0;
        int try_k;
        for (try_k = 0; try_k < 8; ++try_k) {
            LnvNode probe = {0u};
            const char *const items[2] = {"A", "B"};
            LnvResult ar;
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &probe) == LNV_OK);
            LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, probe, items, 2u));
            LNV_CHECK_OK(lnv_node_append(f.ui, inner, probe));
            f.stats.fail_after = try_k;
            ar = lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(probe), LNV_SEM_ACTION_EXPAND, NULL);
            f.stats.fail_after = -1;
            if (ar != LNV_OK) {
                fail_hits++;
                /* Retry cleanly after OOM clears: must open normally AND close normally via popup_closed listener. */
                LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(probe), LNV_SEM_ACTION_EXPAND, NULL));
                LNV_CHECK(lnv_node_get_bool(f.ui, probe, LNV_PROP_OPEN));
                LNV_REQUIRE(f.ui->popups.count > 0u);
                lnv_ui_close_popup(f.ui, LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, f.ui->popups.count - 1u)->content);
                LNV_CHECK(!lnv_node_get_bool(f.ui, probe, LNV_PROP_OPEN));
            }
            lnv_node_destroy(f.ui, probe);
        }
        LNV_CHECK(fail_hits > 0);
    }

    /* 39#23: DockSpace splitter drag inside 2 nested offset containers:
     * (a) pointer capture failure (saturate LNV_UI_MAX_ACTIVE_POINTERS) must not set dragging_splitter_node;
     * (b) valid splitter drag increments state_gen. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, dock));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "left";
    pd.title_utf8 = "Left";
    pd.content = pa;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd.panel_id = "right";
    pd.title_utf8 = "Right";
    pd.content = pb;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "left", LNV_DOCK_DROP_RIGHT, 0.5f));
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    db = lnv_node_window_bounds(f.ui, dock);
    LNV_CHECK(db.x >= 69.0f && db.y >= 49.0f);

    /* Fill all active pointer slots so pointer 999 fails lnv_node_capture_pointer with LIMIT_EXCEEDED. */
    for (k = 0u; k < LNV_UI_MAX_ACTIVE_POINTERS; ++k) {
        LNV_CHECK_OK(lnv_node_capture_pointer(f.ui, inner, 100u + k));
    }
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, db.x + db.w * 0.5f, db.y + db.h * 0.5f, 999u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_wds_dragging_splitter_for_test_(f.ui, dock), -1);
    for (k = 0u; k < LNV_UI_MAX_ACTIVE_POINTERS; ++k) {
        lnv_ui_release_pointer(f.ui, 100u + k);
    }

    gen0 = lnv_wds_state_gen_for_test_(f.ui, dock);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, db.x + db.w * 0.5f, db.y + db.h * 0.5f, 7u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    LNV_CHECK(lnv_wds_dragging_splitter_for_test_(f.ui, dock) >= 0);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_LEFT, db.x + db.w * 0.35f, db.y + db.h * 0.5f, 7u, 0.0f, ++ts);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, db.x + db.w * 0.35f, db.y + db.h * 0.5f, 7u, 0.0f, ++ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ++ts);
    gen1 = lnv_wds_state_gen_for_test_(f.ui, dock);
    LNV_CHECK(gen1 > gen0);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct CbHostImeRec_ {
    uint32_t enable_count;
    LnvRect last_rect;
} CbHostImeRec_;

static LnvResult cb_mock_set_text_input_(void *user, bool enabled, LnvRect rect_vp)
{
    CbHostImeRec_ *r = (CbHostImeRec_ *)user;
    if (r == NULL) return LNV_OK;
    if (enabled) {
        r->enable_count++;
        r->last_rect = rect_vp;
    }
    return LNV_OK;
}

static void cb_count_ev_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (cnt != NULL) (*cnt)++;
}

static void test_pro_combo_box_editable_filterable_and_ro_prefix(void)
{
    static const char *const k_items[] = {"Vulkan", "D3D12", "Metal", "MetalFX", "OpenGL"};
    ProFx_ f;
    CbHostImeRec_ ime;
    LnvUiHostServices host;
    LnvNode outer = {0u}, inner = {0u}, cb = {0u}, btn = {0u};
    LnvValue thv;
    LnvRect wb = {0};
    uint32_t chg_cnt = 0u, sel_cnt = 0u;
    int64_t ts = 100;

    memset(&ime, 0, sizeof(ime));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &ime;
    host.set_text_input = cb_mock_set_text_input_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));

    /* Two nested offset containers (290, 180) per Round 027 test rule. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &inner) == LNV_OK);
    memset(&thv, 0, sizeof(thv));
    thv.type = LNV_VALUE_THICKNESS;
    thv.u.thickness = lnv_thickness(200.0f, 120.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_PADDING, &thv));
    thv.u.thickness = lnv_thickness(90.0f, 60.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, inner, LNV_PROP_PADDING, &thv));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, inner));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_HEIGHT, lnv_length_dp(34.0f)));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 5u));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 0));
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, cb));
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, btn));
    LNV_CHECK_OK(lnv_node_on(f.ui, cb, LNV_UI_EVENT_CHANGE, 0u, cb_count_ev_, &chg_cnt, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, cb, LNV_UI_EVENT_SELECTION_CHANGE, 0u, cb_count_ev_, &sel_cnt, NULL));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    wb = lnv_node_window_bounds(f.ui, cb);
    LNV_CHECK(wb.x >= 289.0f && wb.y >= 179.0f);

    /* 1. Read-only mode: KEY_DOWN prefix-jump works and NEVER requests system text input. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    ct_push_key_(f.ui, (LnvKey)'m', 0u, ts * LNV_NS_PER_MS);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 2); /* "Metal" */
    ct_push_key_(f.ui, (LnvKey)'d', 0u, (ts + 1000) * LNV_NS_PER_MS);
    ts += 1001;
    ta_step_frame_(f.ui, 900.0f, 600.0f, ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1); /* "D3D12" */
    LNV_CHECK_EQ_U64(ime.enable_count, 0u);
    /* External LNV_PROP_TEXT write ignored while editable=false. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, cb, LNV_PROP_TEXT, "Metal"));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);

    /* Open + close without edits -> zero extra events. */
    chg_cnt = 0u; sel_cnt = 0u;
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, false));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_EQ_U64(chg_cnt, 0u);
    LNV_CHECK_EQ_U64(sel_cnt, 0u);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);

    /* 2. filterable && !editable: internal TextField requests text input at nested window coords. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, true));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    {
        const LnvUiNode_ *cbn = lnv_ui_get_node_(f.ui, cb);
        LnvNode tfn = cbn ? cbn->first_child : (LnvNode){0u};
        LNV_REQUIRE(tfn.id != 0u);
        LNV_CHECK(lnv_ui_focused(f.ui).id == tfn.id);
        LNV_CHECK(ime.enable_count > 0u);
        LNV_CHECK(ime.last_rect.x >= 289.0f && ime.last_rect.y >= 179.0f);

        /* Focus/open/close/blur without editing -> zero writes, zero events. */
        chg_cnt = 0u; sel_cnt = 0u;
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, false));
        LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK_EQ_U64(chg_cnt, 0u);
        LNV_CHECK_EQ_U64(sel_cnt, 0u);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);

        /* Single Tab stop: focusing cb redirects to child TextField, Tab commits & moves to btn. */
        LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(lnv_ui_focused(f.ui).id == tfn.id);

        /* Typing auto-opens & filters without committing selectedIndex. */
        chg_cnt = 0u; sel_cnt = 0u;
        ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
        ct_push_text_(f.ui, "met", ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
        LNV_CHECK_EQ_U64(chg_cnt, 0u);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(cb), NULL, 0u), 3u); /* 2 filtered + TextField */

        /* Down highlights "MetalFX" (still not committed); Tab commits it and moves focus to btn! */
        ct_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
        ct_push_key_(f.ui, LNV_KEY_TAB, 0u, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 3); /* "MetalFX" */
        LNV_CHECK(lnv_ui_focused(f.ui).id == btn.id);
        LNV_CHECK(strcmp(lnv_node_get_string(f.ui, tfn, LNV_PROP_TEXT, NULL), "MetalFX") == 0);
        LNV_CHECK_EQ_U64(chg_cnt, 1u);
        LNV_CHECK_EQ_U64(sel_cnt, 1u);

        /* Filter then Esc -> clears filter and restores "MetalFX" without events. */
        chg_cnt = 0u; sel_cnt = 0u;
        LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
        ct_push_text_(f.ui, "op", ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        ct_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 3);
        LNV_CHECK(strcmp(lnv_node_get_string(f.ui, tfn, LNV_PROP_TEXT, NULL), "MetalFX") == 0);
        LNV_CHECK_EQ_U64(chg_cnt, 0u);

        /* Filter then blur -> clears filter and keeps "MetalFX" (filterable must stay in list). */
        ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
        ct_push_text_(f.ui, "zzz", ++ts);
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
        ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
        LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 3);
        LNV_CHECK(strcmp(lnv_node_get_string(f.ui, tfn, LNV_PROP_TEXT, NULL), "MetalFX") == 0);
        LNV_CHECK_EQ_U64(chg_cnt, 0u);
    }

    /* 3. editable && filterable: custom text commits with selectedIndex=-1; arrow+Enter picks item. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, cb, LNV_PROP_TEXT, "Vulkan"));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 0);
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);

    /* Closed Down changes selection directly and updates text. */
    chg_cnt = 0u; sel_cnt = 0u;
    ct_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
    LNV_CHECK(strcmp(lnv_node_get_string(f.ui, cb, LNV_PROP_TEXT, NULL), "D3D12") == 0);
    LNV_CHECK_EQ_U64(chg_cnt, 1u);

    /* Type custom prefix "Met" without arrows -> Enter commits custom text "Met" with selectedIndex = -1. */
    chg_cnt = 0u; sel_cnt = 0u;
    ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ct_push_text_(f.ui, "Met", ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK(lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), -1);
    LNV_CHECK(strcmp(lnv_node_get_string(f.ui, cb, LNV_PROP_TEXT, NULL), "Met") == 0);
    LNV_CHECK_EQ_U64(chg_cnt, 1u);

    /* Type exact match "OpenGL" and blur -> commits selectedIndex = 4. */
    chg_cnt = 0u;
    ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ct_push_text_(f.ui, "OpenGL", ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 4);
    LNV_CHECK(strcmp(lnv_node_get_string(f.ui, cb, LNV_PROP_TEXT, NULL), "OpenGL") == 0);
    LNV_CHECK_EQ_U64(chg_cnt, 1u);

    /* Type "Met", press Down (highlights MetalFX), press Enter -> commits "MetalFX" (index 3). */
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ct_push_text_(f.ui, "Met", ++ts);
    ct_push_key_(f.ui, LNV_KEY_DOWN, 0u, ++ts);
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 3);
    LNV_CHECK(strcmp(lnv_node_get_string(f.ui, cb, LNV_PROP_TEXT, NULL), "MetalFX") == 0);

    /* Type "Bad" then Esc -> reverts both text & selectedIndex cleanly. */
    chg_cnt = 0u;
    ct_push_key_(f.ui, (LnvKey)'a', LNV_MOD_PRIMARY, ++ts);
    ct_push_text_(f.ui, "Bad", ++ts);
    ct_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, ++ts);
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 3);
    LNV_CHECK(strcmp(lnv_node_get_string(f.ui, cb, LNV_PROP_TEXT, NULL), "MetalFX") == 0);
    LNV_CHECK_EQ_U64(chg_cnt, 0u);

    /* Turning both switches OFF destroys internal TextField and restores tabIndex=0. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, false));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, false));
    ta_step_frame_(f.ui, 900.0f, 600.0f, ++ts);
    {
        const LnvUiNode_ *cbn = lnv_ui_get_node_(f.ui, cb);
        LNV_REQUIRE(cbn != NULL);
        LNV_CHECK(cbn->first_child.id == 0u);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_TAB_INDEX), 0);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void ps_read_rgba_(LnvGpuDevice *dev, LnvGpuTexture tex, uint32_t w, uint32_t h, unsigned char *out_rgba)
{
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t pitch = (w * 4u + 255u) & ~255u;
    unsigned char *raw = (unsigned char *)malloc((size_t)pitch * (size_t)h);
    uint32_t y;
    LNV_REQUIRE(raw != NULL);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = w;
    reg.height = h;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, pitch);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)pitch * (uint64_t)h) == LNV_OK);
    for (y = 0u; y < h; ++y) {
        memcpy(out_rgba + (size_t)y * (size_t)w * 4u, raw + (size_t)y * (size_t)pitch, (size_t)w * 4u);
    }
    lnv_gpu_buffer_destroy(dev, rb);
    free(raw);
}

static LnvValue ps_thickness_val_(float l, float t, float r, float b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(l, t, r, b);
    return v;
}

static LnvValue ps_color_val_(LnvColor8 c)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COLOR;
    v.u.color = c;
    return v;
}

/* PR #323 / Round 028 Item 2: verify 1-DIP horizontal and vertical dividers in PropertyGrid and
 * TableView land cleanly on integer physical pixels (no .5 ambiguity, uniform physical thickness)
 * at 1.25x, 1.5x, and 1.75x inside >=2 nested containers with non-zero offsets. */
static void test_pro_divider_pixel_snap_fractional_dpi(void)
{
    static const float k_scales[3] = {1.25f, 1.5f, 1.75f};
    uint32_t si;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvTheme *th = NULL;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    FocusPropSource_ ps;
    LnvNode outer = {0u}, inner = {0u}, pg = {0u};

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
        gdd.flags = 0u;
        if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
            lnv_context_destroy(ctx);
            return;
        }
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.render2d = r2d;
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    {
        LnvThemeToken toks[6];
        LnvThemeDesc td = lnv_theme_desc_default();
        toks[0].name = "color.surface"; toks[0].value = ps_color_val_(lnv_color8(255u, 255u, 255u, 255u));
        toks[1].name = "color.surfaceSubtle"; toks[1].value = ps_color_val_(lnv_color8(255u, 255u, 255u, 255u));
        toks[2].name = "color.border"; toks[2].value = ps_color_val_(lnv_color8(0u, 0u, 255u, 255u));
        toks[3].name = "color.borderStrong"; toks[3].value = ps_color_val_(lnv_color8(255u, 0u, 0u, 255u));
        toks[4].name = "color.text"; toks[4].value = ps_color_val_(lnv_color8(255u, 255u, 255u, 255u));
        toks[5].name = "color.textMuted"; toks[5].value = ps_color_val_(lnv_color8(255u, 255u, 255u, 255u));
        td.base = ui->theme;
        td.tokens = toks;
        td.token_count = 6u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &th) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
    }

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &inner) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    {
        LnvValue p1 = ps_thickness_val_(13.0f, 17.0f, 4.0f, 4.0f);
        LnvValue p2 = ps_thickness_val_(7.0f, 9.0f, 4.0f, 4.0f);
        LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &p1));
        LNV_CHECK_OK(lnv_node_set(ui, inner, LNV_PROP_PADDING, &p2));
    }
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, pg, LNV_PROP_ROW_HEIGHT, 29.0f));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, true));
    ps.base.vtbl = &g_fp_vtbl_;
    ps.count = 4u;
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, &ps.base));
    LNV_CHECK_OK(lnv_node_append(ui, inner, pg));
    LNV_CHECK_OK(lnv_node_append(ui, outer, inner));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), outer));

    for (si = 0u; si < 3u; ++si) {
        float scale = k_scales[si];
        uint32_t expected_px = (uint32_t)floorf(1.0f * scale + 0.5f);
        uint32_t w = (uint32_t)ceilf(320.0f * scale);
        uint32_t h = (uint32_t)ceilf(280.0f * scale);
        LnvGpuTextureDesc td;
        LnvGpuTexture tex = {0u};
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        unsigned char *px = (unsigned char *)malloc((size_t)w * (size_t)h * 4u);
        LnvRect wb;
        uint32_t sample_x, y, red_runs = 0u, blue_runs = 0u, run_len = 0u;
        bool in_red = false, in_blue = false;
        LNV_REQUIRE(px != NULL);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = w;
        td.height = h;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

        fi.width = 320.0f;
        fi.height = 280.0f;
        fi.content_scale = scale;
        fi.time_ns = (int64_t)(si + 1u) * 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(255u, 255u, 255u, 255u);
        rt.content_scale = scale;
        rt.time_ns = fi.time_ns;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        ps_read_rgba_(dev, tex, w, h, px);

        wb = lnv_node_window_bounds(ui, pg);
        sample_x = (uint32_t)((wb.x + 12.0f) * scale);
        LNV_REQUIRE(sample_x < w);
        /* Scan inside PropertyGrid vertically (skipping top/bottom outer stroke). */
        for (y = (uint32_t)((wb.y + 4.0f) * scale); y < (uint32_t)((wb.y + wb.h - 4.0f) * scale) && y < h; ++y) {
            const unsigned char *p = px + ((size_t)y * (size_t)w + sample_x) * 4u;
            bool is_red = (p[0] > 220u && p[1] < 40u && p[2] < 40u);
            bool is_blue = (p[2] > 220u && p[0] < 160u && p[1] < 160u);
            if (is_red) {
                if (!in_red) { in_red = true; run_len = 1u; red_runs++; }
                else run_len++;
            } else if (in_red) {
                in_red = false;
                if (run_len != expected_px) {
                    lnv_test_failf(__FILE__, __LINE__, "scale=%.2f red divider at y=%u had thickness %u px (expected %u px)",
                                   (double)scale, (unsigned)(y - run_len), (unsigned)run_len, (unsigned)expected_px);
                }
            }
            if (is_blue) {
                if (!in_blue) { in_blue = true; run_len = 1u; blue_runs++; }
                else run_len++;
            } else if (in_blue) {
                in_blue = false;
                if (run_len != expected_px) {
                    lnv_test_failf(__FILE__, __LINE__, "scale=%.2f blue row divider at y=%u had thickness %u px (expected %u px)",
                                   (double)scale, (unsigned)(y - run_len), (unsigned)run_len, (unsigned)expected_px);
                }
            }
        }
        LNV_CHECK(red_runs >= 2u); /* group header divider + desc top divider */
        LNV_CHECK(blue_runs >= 3u); /* property row dividers */

        /* Verify helper snaps half-pixel DIP inputs onto exact integer physical pixels. */
        {
            static const float k_half_y[3] = {262.8f, 100.333336f, 100.285713f};
            LnvRect hr = lnv_w_snap_hrule_(10.0f, k_half_y[si], 100.0f, 1.0f, scale);
            LnvRect vr = lnv_w_snap_vrule_(k_half_y[si], 10.0f, 1.0f, 100.0f, scale);
            float hy0 = hr.y * scale, hy1 = (hr.y + hr.h) * scale;
            float vx0 = vr.x * scale, vx1 = (vr.x + vr.w) * scale;
            LNV_CHECK(fabsf(hy0 - floorf(hy0 + 0.5f)) < 1e-3f);
            LNV_CHECK(fabsf(hy1 - floorf(hy1 + 0.5f)) < 1e-3f);
            LNV_CHECK_EQ_INT((int)floorf((hy1 - hy0) + 0.5f), (int)expected_px);
            LNV_CHECK(fabsf(vx0 - floorf(vx0 + 0.5f)) < 1e-3f);
            LNV_CHECK(fabsf(vx1 - floorf(vx1 + 0.5f)) < 1e-3f);
            LNV_CHECK_EQ_INT((int)floorf((vx1 - vx0) + 0.5f), (int)expected_px);
        }
        free(px);
        lnv_gpu_texture_destroy(dev, tex);
    }

    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, NULL));
    lnv_node_destroy(ui, outer);
    lnv_theme_release(th);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}

static void test_pro_text_area_get_text_buf_cap_zero(void)
{
    ProFx_ f;
    LnvNode ta = {0};
    size_t written = 0u, total = 0u;
    char small[4];
    char ubuf[6]; /* 5 usable bytes; "a\xE4\xB8\xADz" (1+3+1) vs "a\xE4\xB8\xAD\xE6\x96\x87" (1+3+3=7) */
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, ta) == LNV_OK);
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "hello", 5u));
    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &total));
    LNV_CHECK_EQ_U64(total, 5u);
    LNV_CHECK_EQ_INT(lnv_text_area_get_text(f.ui, ta, 0u, NULL, 0u, &written), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(written, 0u);
    LNV_CHECK_EQ_INT(lnv_text_area_get_text(f.ui, ta, 0u, small, sizeof(small), &written), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(written, 3u);
    LNV_CHECK(strcmp(small, "hel") == 0);
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, written, small, sizeof(small), &written));
    LNV_CHECK_EQ_U64(written, 2u);
    LNV_CHECK(strcmp(small, "lo") == 0);
    /* UTF-8 codepoint boundary truncation: "a中文" = 1+3+3 bytes, buf_cap=6 -> 5 bytes max -> "a中" (4 B). */
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "a\xE4\xB8\xAD\xE6\x96\x87", 7u));
    LNV_CHECK_EQ_INT(lnv_text_area_get_text(f.ui, ta, 0u, ubuf, sizeof(ubuf), &written), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(written, 4u);
    LNV_CHECK(strcmp(ubuf, "a\xE4\xB8\xAD") == 0);
    pro_fx_destroy_(&f);
}

typedef struct EvArgsCap_ {
    uint32_t sel_calls;
    bool sel_had_args;
    uint32_t sel_primary;
    uint32_t sel_count;
    uint32_t act_calls;
    bool act_had_args;
    uint32_t act_index;
    uint64_t act_key;
} EvArgsCap_;

static void ev_cap_sel_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    EvArgsCap_ *c = (EvArgsCap_ *)user;
    LNV_UNUSED(ui);
    c->sel_calls++;
    c->sel_had_args = (ev != NULL && ev->args != NULL);
    if (c->sel_had_args) {
        const LnvListSelectionEventArgs *a = (const LnvListSelectionEventArgs *)ev->args;
        c->sel_primary = a->primary_index;
        c->sel_count = a->selected_count;
    }
}

static void ev_cap_act_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    EvArgsCap_ *c = (EvArgsCap_ *)user;
    LNV_UNUSED(ui);
    c->act_calls++;
    c->act_had_args = (ev != NULL && ev->args != NULL);
    if (c->act_had_args) {
        const LnvListItemEventArgs *a = (const LnvListItemEventArgs *)ev->args;
        c->act_index = a->index;
        c->act_key = a->key;
    }
}

static void test_pro_table_and_tree_event_args(void)
{
    ProFx_ f;
    LnvNode tbl = {0}, tv = {0};
    LnvTableColumnDesc col = lnv_table_column_desc_default();
    uint32_t keys[3] = {101u, 202u, 303u};
    Pr3ListModel_ lm;
    Pr3TreeModel_ tm;
    EvArgsCap_ tc, vc;
    int64_t ts = 10000;

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_pr3_lm_vtbl_;
    lm.count = 3u;
    lm.keys = keys;
    memset(&tm, 0, sizeof(tm));
    tm.base.vtbl = &g_pr3_tm_vtbl_;
    tm.root_count = 3u;
    memset(&tc, 0, sizeof(tc));
    memset(&vc, 0, sizeof(vc));

    LNV_REQUIRE(pro_fx_init_(&f));

    /* TableView: onSelectionChange + onItemActivate must carry non-NULL args. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tbl) == LNV_OK);
    col.column_id = 1u;
    col.title_utf8 = "Name";
    col.width_dip = 160.0f;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, &col, 1u));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_node_on(f.ui, tbl, LNV_UI_EVENT_SELECTION_CHANGE, 0u, ev_cap_sel_, &tc, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, tbl, LNV_UI_EVENT_ITEM_ACTIVATE, 0u, ev_cap_act_, &tc, NULL));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, 1u, true));
    LNV_CHECK_EQ_U64(tc.sel_calls, 1u);
    LNV_CHECK(tc.sel_had_args);
    LNV_CHECK_EQ_U64(tc.sel_primary, 1u);
    LNV_CHECK_EQ_U64(tc.sel_count, 1u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tbl, LNV_FOCUS_PROGRAM));
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    LNV_CHECK_EQ_U64(tc.act_calls, 1u);
    LNV_CHECK(tc.act_had_args);
    LNV_CHECK_EQ_U64(tc.act_index, 1u);
    LNV_CHECK_EQ_U64(tc.act_key, 202ull);
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, LNV_LIST_NO_INDEX, true));
    LNV_CHECK_EQ_U64(tc.sel_calls, 2u);
    LNV_CHECK(tc.sel_had_args);
    LNV_CHECK_EQ_U64(tc.sel_primary, LNV_LIST_NO_INDEX);
    LNV_CHECK_EQ_U64(tc.sel_count, 0u);

    /* TreeView: index/primary_index is flattened visible row; key is node_id. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_SELECTION_CHANGE, 0u, ev_cap_sel_, &vc, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_ITEM_ACTIVATE, 0u, ev_cap_act_, &vc, NULL));
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 2ull, true));
    LNV_CHECK_EQ_U64(vc.sel_calls, 1u);
    LNV_CHECK(vc.sel_had_args);
    LNV_CHECK_EQ_U64(vc.sel_primary, 1u);
    LNV_CHECK_EQ_U64(vc.sel_count, 1u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    ct_push_key_(f.ui, LNV_KEY_RETURN, 0u, ++ts);
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    LNV_CHECK_EQ_U64(vc.act_calls, 1u);
    LNV_CHECK(vc.act_had_args);
    LNV_CHECK_EQ_U64(vc.act_index, 1u);
    LNV_CHECK_EQ_U64(vc.act_key, 2ull);
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 0ull, true));
    LNV_CHECK_EQ_U64(vc.sel_calls, 2u);
    LNV_CHECK(vc.sel_had_args);
    LNV_CHECK_EQ_U64(vc.sel_primary, LNV_LIST_NO_INDEX);
    LNV_CHECK_EQ_U64(vc.sel_count, 0u);

    pro_fx_destroy_(&f);
}

/* ==== Batch 4 PR 1 Regression Tests (43#1,#2,#4,#5,#6,#9,#10,#13,#16,#18,#19) ================= */

typedef struct B4TfOverrideCtx_ {
    LnvNode tf;
    bool    armed;
} B4TfOverrideCtx_;

static void b4_tf_change_override_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    B4TfOverrideCtx_ *ctx = (B4TfOverrideCtx_ *)user;
    LNV_UNUSED(ev);
    if (ctx->armed) {
        (void)lnv_node_set_string(ui, ctx->tf, LNV_PROP_TEXT, "x");
    }
}

static void test_b4_w1_text_field_undo_reentry_and_maxlen(void)
{
    ProFx_ f;
    LnvNode tf = {0};
    B4TfOverrideCtx_ octx;
    LnvEvent ev;
    LnvValue v;
    const char *tx;

    /* 43#1: CHANGE handler overriding TEXT during Ctrl+Z clears undo stack; undo_pos must not wrap. */
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    octx.tf = tf;
    octx.armed = false;
    LNV_CHECK_OK(lnv_node_on(f.ui, tf, LNV_UI_EVENT_CHANGE, 0u, b4_tf_change_override_, &octx, NULL));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.u.text.text = "a";
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 2000000LL);
    /* Break coalescing by moving cursor and typing a second character (ds_push_key_ advances +2ms). */
    ds_push_key_(f.ui, LNV_KEY_LEFT, 0u, 3000000LL);
    ds_push_key_(f.ui, LNV_KEY_RIGHT, 0u, 6000000LL);
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.u.text.text = "b";
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 10000000LL);
    /* Now arm override so Ctrl+Z clears the undo stack mid-undo. */
    octx.armed = true;
    ds_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, 11000000LL);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 15000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "x") == 0);
    /* Second Ctrl+Z must be a safe no-op (previously read undo[UINT32_MAX - 1]). */
    ds_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, 16000000LL);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 20000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "x") == 0);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);

    /* 43#16: maxLength clamping during undo must not cause redo to over-delete. */
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "abcdefXYZ"));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
    /* Select all -> wait, use direct keys: Home, Right x3, Shift+Right x3, BackSpace. */
    ds_push_key_(f.ui, LNV_KEY_HOME, 0u, 2000000LL);
    for (int i = 0; i < 3; ++i) ds_push_key_(f.ui, LNV_KEY_RIGHT, 0u, 3000000LL + i * 1000000LL);
    for (int i = 0; i < 3; ++i) ds_push_key_(f.ui, LNV_KEY_RIGHT, LNV_MOD_SHIFT, 6000000LL + i * 1000000LL);
    ds_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, 9000000LL);
    LNV_CHECK_OK(lnv_node_get(f.ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 6u && memcmp(v.u.str.ptr, "abcXYZ", 6u) == 0);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tf, LNV_PROP_MAX_LENGTH, 7));
    ds_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, 10000000LL);
    LNV_CHECK_OK(lnv_node_get(f.ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 7u && memcmp(v.u.str.ptr, "abcdXYZ", 7u) == 0);
    ds_push_key_(f.ui, (LnvKey)'y', LNV_MOD_PRIMARY, 11000000LL);
    LNV_CHECK_OK(lnv_node_get(f.ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 6u && memcmp(v.u.str.ptr, "abcXYZ", 6u) == 0);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-1102: undoing a pure deletion (or redoing a pure insertion) when text is already at maxLength
 * must still advance undo_pos instead of stalling the undo stack. */
static void test_ki1102_text_field_undo_pure_delete_at_max_length(void)
{
    ProFx_ f;
    LnvNode tf = {0};
    const char *tx;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "abcd"));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, LNV_KEY_END, 0u, 2000000LL);

    /* Entry 0: pure delete 'd' -> "abc" (pos=3, old="d", new=""). */
    ds_push_key_(f.ui, LNV_KEY_BACKSPACE, 0u, 4000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "abc") == 0);

    /* Text is now at maxLength = 3. */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tf, LNV_PROP_MAX_LENGTH, 3));

    /* Ctrl+Z: pure deletion undo is clamped to 0 chars, text stays "abc",
     * and undo_pos MUST advance from 1 to 0 (with old_len updated to 0). */
    ds_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, 6000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "abc") == 0);

    /* Raise maxLength back up and press Ctrl+Z again:
     * - Fixed: undo_pos is already 0, so text stays "abc".
     * - Unfixed: undo_pos stayed stuck at 1, so Ctrl+Z unexpectedly resurrects "abcd". */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tf, LNV_PROP_MAX_LENGTH, 10));
    ds_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, 8000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "abc") == 0);

    /* Also test redo of pure insertion clamped at maxLength = 3. */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tf, LNV_PROP_MAX_LENGTH, 3));
    ds_push_key_(f.ui, (LnvKey)'y', LNV_MOD_PRIMARY, 10000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "abc") == 0);

    /* After clamped redo (undo_pos=1, new_len=0), raising maxLength and undoing must stay "abc". */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tf, LNV_PROP_MAX_LENGTH, 10));
    ds_push_key_(f.ui, (LnvKey)'z', LNV_MOD_PRIMARY, 12000000LL);
    tx = lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(tx != NULL && strcmp(tx, "abc") == 0);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct B4PgSrc_ {
    LnvPropertySource base;
    LnvUi            *ui;
    LnvNode           pg;
    bool             *refreshed_ptr;
    int32_t           val;
} B4PgSrc_;

static uint32_t b4pg_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 1u; }
static LnvResult b4pg_entry_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    if (idx != 0u) return LNV_ERR_NOT_FOUND;
    *out = lnv_property_entry_default();
    out->id = 1u;
    out->group_utf8 = "G";
    out->name_utf8 = "Count";
    out->type = LNV_VALUE_INT32;
    return LNV_OK;
}
static LnvResult b4pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const B4PgSrc_ *p = (const B4PgSrc_ *)s;
    LNV_UNUSED(id);
    if (p->refreshed_ptr != NULL && !*p->refreshed_ptr) {
        *p->refreshed_ptr = true;
        (void)lnv_property_grid_refresh(p->ui, p->pg);
    }
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_INT32;
    out->u.i = p->val;
    return LNV_OK;
}
static LnvResult b4pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    B4PgSrc_ *p = (B4PgSrc_ *)s;
    LNV_UNUSED(id);
    if (v->type == LNV_VALUE_INT32) p->val = v->u.i;
    return LNV_OK;
}

typedef struct B4PgToggleSrc_ {
    LnvPropertySource base;
    LnvUi            *ui;
    LnvNode           pg;
    bool              in_draw;
    bool             *toggled_ptr;
    bool             *b_drawn_ptr;
} B4PgToggleSrc_;

static uint32_t b4pg_tog_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 38u; }
static LnvResult b4pg_tog_entry_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    if (idx >= 38u) return LNV_ERR_NOT_FOUND;
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = (idx == 0u) ? "A" : "B";
    out->name_utf8 = (idx == 0u) ? "First" : "ItemB";
    out->type = LNV_VALUE_INT32;
    return LNV_OK;
}
static LnvResult b4pg_tog_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const B4PgToggleSrc_ *p = (const B4PgToggleSrc_ *)s;
    if (p->in_draw) {
        if (id == 1u && p->toggled_ptr != NULL && !*p->toggled_ptr) {
            *p->toggled_ptr = true;
            LNV_CHECK_EQ_INT(lnv_property_grid_toggle_group(p->ui, p->pg, "B"), LNV_ERR_PRECONDITION);
        } else if (id > 1u && p->toggled_ptr != NULL && *p->toggled_ptr && p->b_drawn_ptr != NULL) {
            *p->b_drawn_ptr = true;
        }
    }
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_INT32;
    out->u.i = (int32_t)id;
    return LNV_OK;
}
static LnvResult b4pg_tog_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{ LNV_UNUSED(s); LNV_UNUSED(id); LNV_UNUSED(v); return LNV_OK; }

static void b4_wheel_seen_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*cnt)++;
}

static void test_b4_w2_property_grid_reflection_and_get_value_refresh(void)
{
    static const LnvPropertySourceVtbl k_vtbl = {
        (uint32_t)sizeof(LnvPropertySourceVtbl), b4pg_count_, b4pg_entry_, b4pg_get_, b4pg_set_
    };
    static const LnvPropertySourceVtbl k_tog_vtbl = {
        (uint32_t)sizeof(LnvPropertySourceVtbl), b4pg_tog_count_, b4pg_tog_entry_, b4pg_tog_get_, b4pg_tog_set_
    };
    ProFx_ f;
    LnvNode btn = {0};
    LnvPropertySource *ref = NULL;
    uint32_t cnt = 0u, i;
    bool found_text = false;
    B4PgSrc_ ps;

    /* 43#2: reflected Button TEXT must NOT be marked read_only. */
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_property_source_from_ui_node(f.ui, btn, &ref));
    cnt = ref->vtbl->count(ref);
    for (i = 0u; i < cnt; ++i) {
        LnvPropertyEntry e;
        LNV_CHECK_OK(ref->vtbl->describe(ref, i, &e));
        if (e.id == LNV_PROP_TEXT) {
            LnvValue v;
            found_text = true;
            LNV_CHECK(!e.read_only);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_STRING;
            v.u.str.ptr = "Edited";
            v.u.str.len = 6u;
            LNV_CHECK_OK(ref->vtbl->set_value(ref, e.id, &v));
        }
    }
    LNV_CHECK(found_text);
    lnv_property_source_destroy(ref);

    /* 43#6: get_value calling lnv_property_grid_refresh during measure/draw must not UAF. */
    {
        LnvContext *gctx = NULL;
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvTextEngine *te = NULL;
        LnvUi *gui = NULL;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvGpuTextureDesc td;
        LnvGpuTexture tex = {0u};
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LnvNode gpg = {0u};
        LNV_REQUIRE(lnv_context_create(NULL, &gctx) == LNV_OK);
        gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        LnvResult gr = lnv_gpu_device_create(gctx, &gdd, &dev);
        if (gr != LNV_OK) {
            gdd.flags = 0u;
            gr = lnv_gpu_device_create(gctx, &gdd, &dev);
            if (gr != LNV_OK) {
#if defined(__linux__) && !defined(__ANDROID__)
                if (gr == LNV_ERR_UNSUPPORTED) {
                    fprintf(stderr, "[skip] ui.pro.b4_w2 PropertyGrid draw test: optional backend unavailable (%s)\n",
                            lnv_result_name(gr));
                    lnv_context_destroy(gctx);
                    pro_fx_destroy_(&f);
                    return;
                }
#endif
                lnv_test_failf(__FILE__, __LINE__,
                               "ui.pro.b4_w2 PropertyGrid draw test: GPU device create failed (%s): %s",
                               lnv_result_name(gr), lnv_context_last_error(gctx));
                lnv_context_destroy(gctx);
                pro_fx_destroy_(&f);
                return;
            }
        }
        LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
        LNV_REQUIRE(lnv_text_engine_create(gctx, NULL, &te) == LNV_OK);
        ud.render2d = r2d;
        ud.text = te;
        LNV_REQUIRE(lnv_ui_create(gctx, &ud, &gui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        gui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(gui, LNV_WIDGET_PROPERTY_GRID, &gpg) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(gui, lnv_ui_root(gui), gpg));
        LNV_CHECK_OK(lnv_node_set_length(gui, gpg, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_length(gui, gpg, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        bool refreshed = false;
        memset(&ps, 0, sizeof(ps));
        ps.base.vtbl = &k_vtbl;
        ps.ui = gui;
        ps.pg = gpg;
        ps.refreshed_ptr = &refreshed;
        ps.val = 42;
        LNV_CHECK_OK(lnv_property_grid_set_source(gui, gpg, &ps.base));
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 320u;
        td.height = 220u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
        pro_step_frame_(gui, 320.0f, 220.0f, 1000000LL);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.content_scale = 1.0f;
        rt.time_ns = 1000000LL;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(gui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        LNV_CHECK(refreshed);
        LNV_CHECK_OK(lnv_property_grid_set_source(gui, gpg, NULL));
        /* PR #374 #6, KI-2017: get_value calling toggle_group during draw does not take the rows away that are drawn. */
        {
            B4PgToggleSrc_ ts;
            bool toggled = false;
            bool b_drawn = false;
            memset(&ts, 0, sizeof(ts));
            ts.base.vtbl = &k_tog_vtbl;
            ts.ui = gui;
            ts.pg = gpg;
            ts.toggled_ptr = &toggled;
            ts.b_drawn_ptr = &b_drawn;
            LNV_CHECK_OK(lnv_node_set_length(gui, gpg, LNV_PROP_HEIGHT, lnv_length_dp(1200.0f)));
            LNV_CHECK_OK(lnv_node_set_float(gui, gpg, LNV_PROP_NAME_COLUMN_RATIO, 0.42f));
            LNV_CHECK_OK(lnv_property_grid_set_source(gui, gpg, &ts.base));
            pro_step_frame_(gui, 320.0f, 1220.0f, 2000000LL);
            ts.in_draw = true;
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            rt.time_ns = 2000000LL;
            LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_draw(gui, canvas));
            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
            LNV_CHECK(toggled);
            LNV_CHECK(b_drawn);
            LNV_CHECK_OK(lnv_property_grid_set_source(gui, gpg, NULL));
        }
        lnv_gpu_texture_destroy(dev, tex);
        lnv_ui_destroy(gui);
        lnv_text_engine_destroy(te);
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(gctx);
    }
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_w4_text_area_preedit_home_end_and_sem(void)
{
    ProFx_ f;
    LnvNode ta = {0}, tf = {0}, rt = {0};
    LnvEvent ev;
    LnvTextRange sel = {0u, 0u};
    size_t len = 0u;
    LnvSemanticInfo si;
    LnvRect rects[8];
    uint32_t total = 0u, us = 0u, ue = 0u, boff = 0u;
    char pre[81];

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_WORD_WRAP, true));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "abcd", 4u));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));

    /* 43#4: 80B preedit + word wrap + End/Shift+Home/Ctrl+C must keep caret <= len. */
    memset(pre, 'p', 80u);
    pre[80u] = '\0';
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.u.editing.text = pre;
    ev.u.editing.cursor = 80;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 2000000LL);
    ds_push_key_(f.ui, LNV_KEY_END, 0u, 3000000LL);
    LNV_CHECK_OK(lnv_text_area_byte_length(f.ui, ta, &len));
    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &sel));
    LNV_CHECK(sel.start_byte <= len && sel.end_byte <= len);
    ds_push_key_(f.ui, LNV_KEY_HOME, LNV_MOD_SHIFT, 4000000LL);
    ds_push_key_(f.ui, (LnvKey)'c', LNV_MOD_PRIMARY, 5000000LL);
    LNV_CHECK_OK(lnv_text_area_get_selection(f.ui, ta, &sel));
    LNV_CHECK(sel.start_byte <= len && sel.end_byte <= len);

    /* Clear preedit and test 43#18 TextArea sem_info selection. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.u.editing.text = "";
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 10000000LL);
    sel.start_byte = 1u; sel.end_byte = 3u;
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, sel));
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(ta), &si));
    LNV_CHECK(si.has_text_selection);
    LNV_CHECK_EQ_U64(si.text_sel_start, 1u);
    LNV_CHECK_EQ_U64(si.text_sel_end, 3u);

    /* 43#9: 5000-line doc semantic_text_rects shapes and iterates only visible rows (top & bottom). */
    {
        size_t big_len = 5000u * 6u;
        char *big = (char *)malloc(big_len + 1u);
        size_t i;
        uint32_t s0, s1, it0, it1;
        LNV_REQUIRE(big != NULL);
        for (i = 0u; i < 5000u; ++i) memcpy(big + i * 6u, "hello\n", 6u);
        big[big_len] = '\0';
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, big, big_len));
        free(big);
        pro_step_frame_(f.ui, 400.0f, 300.0f, 11000000LL);
        s0 = lnv_text_area_shape_count_for_test_(f.ui, ta);
        it0 = lnv_text_area_sem_rect_iters_for_test_(f.ui, ta);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(ta), 0u, (uint32_t)big_len,
                                                rects, 8u, &total));
        s1 = lnv_text_area_shape_count_for_test_(f.ui, ta);
        it1 = lnv_text_area_sem_rect_iters_for_test_(f.ui, ta);
        LNV_CHECK(total > 0u && total < 20u);
        LNV_CHECK((s1 - s0) <= 20u);
        LNV_CHECK((it1 - it0) > 0u && (it1 - it0) <= 20u);
        /* Scroll to bottom via Ctrl+End and verify offscreen lines above viewport are NOT iterated/shaped. */
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
        ds_push_key_(f.ui, LNV_KEY_END, LNV_MOD_PRIMARY, 12000000LL);
        pro_step_frame_(f.ui, 400.0f, 300.0f, 16000000LL);
        s0 = lnv_text_area_shape_count_for_test_(f.ui, ta);
        it0 = lnv_text_area_sem_rect_iters_for_test_(f.ui, ta);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(ta), 0u, (uint32_t)big_len,
                                                rects, 8u, &total));
        s1 = lnv_text_area_shape_count_for_test_(f.ui, ta);
        it1 = lnv_text_area_sem_rect_iters_for_test_(f.ui, ta);
        LNV_CHECK(total > 0u && total < 20u);
        LNV_CHECK((s1 - s0) <= 20u);
        LNV_CHECK((it1 - it0) > 0u && (it1 - it0) <= 20u);
    }

    /* 43#18: TextField implements unit_range/rects/hit_test; RichText sub_id=0 exposes selection. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    /* Arrange with empty text so bounds are valid while st->text_cache.layout stays NULL. */
    pro_step_frame_(f.ui, 400.0f, 300.0f, 17000000LL);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "Hello World"));
    /* PR #374 Part 2: hit_test before first measure (layout == NULL) must return nearest boundary (11). */
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si));
    boff = 0u;
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, lnv_semantic_id_node(tf),
                                               lnv_vec2(si.bounds_dip.x + si.bounds_dip.w - 4.0f,
                                                        si.bounds_dip.y + si.bounds_dip.h * 0.5f),
                                               &boff));
    LNV_CHECK_EQ_U64(boff, 11u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 18000000LL);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, lnv_semantic_id_node(tf), 0u, 2u, &us, &ue));
    LNV_CHECK_EQ_U64(us, 0u);
    LNV_CHECK_EQ_U64(ue, 11u);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(tf), 0u, 5u, rects, 8u, &total));
    LNV_CHECK(total >= 1u);
    LNV_CHECK(rects[0].w > 0.0f && rects[0].w < 100.0f);
    /* Right of text in empty space must return nearest code-point boundary (11), not 0. */
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, lnv_semantic_id_node(tf),
                                               lnv_vec2(rects[0].x + 180.0f, rects[0].y + 2.0f), &boff));
    LNV_CHECK_EQ_U64(boff, 11u);
    /* PR #374 Part 2: hit_test during active IME preedit must also return nearest committed boundary (11). */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, LNV_KEY_END, 0u, 18100000LL);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.u.editing.text = "kana";
    ev.u.editing.cursor = 4;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 21000000LL);
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tf), &si));
    boff = 0u;
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, lnv_semantic_id_node(tf),
                                               lnv_vec2(si.bounds_dip.x + si.bounds_dip.w - 4.0f,
                                                        si.bounds_dip.y + si.bounds_dip.h * 0.5f),
                                               &boff));
    LNV_CHECK_EQ_U64(boff, 11u);
    ev.u.editing.text = "";
    ev.u.editing.cursor = 0;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 22000000LL);
    /* PR #374 #9: TextField semantic_text_rects heap fallback must report > 8 rects on nested bidi text. */
    {
        /* UAX #9 nesting levels 0..9: visual order interleaves a0,b1,a2,b3,... so selecting [0, end_of_a9)
         * produces 10 disjoint visual selection rectangles from one contiguous logical range. */
        const char *bidi =
            "a"
            "\xE2\x80\xAB\xD7\x90"
            "\xE2\x80\xAA" "a"
            "\xE2\x80\xAB\xD7\x90"
            "\xE2\x80\xAA" "a"
            "\xE2\x80\xAB\xD7\x90"
            "\xE2\x80\xAA" "a"
            "\xE2\x80\xAB\xD7\x90"
            "\xE2\x80\xAA" "a"
            "\xE2\x80\xAB\xD7\x90"
            "m"
            "\xD7\x91\xE2\x80\xAC"
            "b\xE2\x80\xAC"
            "\xD7\x91\xE2\x80\xAC"
            "b\xE2\x80\xAC"
            "\xD7\x91\xE2\x80\xAC"
            "b\xE2\x80\xAC"
            "\xD7\x91\xE2\x80\xAC"
            "b\xE2\x80\xAC"
            "\xD7\x91\xE2\x80\xAC"
            "b";
        const char *mid_ptr = strchr(bidi, 'm');
        uint32_t sel_end = (uint32_t)(mid_ptr - bidi);
        uint32_t bidi_total = 0u;
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(380.0f)));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, bidi));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 23000000LL);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(tf), 0u, sel_end,
                                                rects, 8u, &bidi_total));
        LNV_CHECK(bidi_total > 8u);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    }
    /* With scroll_x > 0, rects for a visible slice translate left accordingly. */
    {
        float unscroll_x = 0.0f;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT,
                                         "0123456789abcdefghijklmnopqrstuvwxyzAB"));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 24000000LL);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(tf), 18u, 23u, rects, 8u, &total));
        LNV_CHECK(total >= 1u);
        unscroll_x = rects[0].x;
        LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
        ds_push_key_(f.ui, LNV_KEY_END, 0u, 25000000LL);
        pro_step_frame_(f.ui, 400.0f, 300.0f, 28000000LL);
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, lnv_semantic_id_node(tf), 18u, 23u, rects, 8u, &total));
        LNV_CHECK(total >= 1u);
        LNV_CHECK(rects[0].x < unscroll_x);
    }

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, rt));
    {
        LnvRichTextSpan sp;
        memset(&sp, 0, sizeof(sp));
        sp.text_utf8 = "RichText";
        LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, &sp, 1u));
    }
    pro_step_frame_(f.ui, 400.0f, 300.0f, 30000000LL);
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(rt), &si));
    LNV_CHECK(si.has_text_selection);
    /* PR #374 #10: SELECTABLE == false must report has_text_selection == false with empty range. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, rt, LNV_PROP_SELECTABLE, false));
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(rt), &si));
    LNV_CHECK(!si.has_text_selection);
    LNV_CHECK_EQ_U64(si.text_sel_start, 0u);
    LNV_CHECK_EQ_U64(si.text_sel_end, 0u);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct B4SbDestroyModel_ {
    LnvModel base;
    LnvUi   *ui;
    LnvNode  sb;
    float    val;
    bool     destroyed;
} B4SbDestroyModel_;

static LnvResult b4sbm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(path);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_FLOAT;
    out->u.f = ((B4SbDestroyModel_ *)m)->val;
    return LNV_OK;
}
static LnvResult b4sbm_set_(LnvModel *m, const char *path, const LnvValue *v)
{
    B4SbDestroyModel_ *d = (B4SbDestroyModel_ *)m;
    LNV_UNUSED(path); LNV_UNUSED(v);
    if (!d->destroyed) {
        d->destroyed = true;
        lnv_node_destroy(d->ui, d->sb);
    }
    return LNV_OK;
}
static LnvResult b4sbm_sub_(LnvModel *m, const char *p, LnvModelChangedFn fn, void *u, uint64_t *t)
{ LNV_UNUSED(m); LNV_UNUSED(p); LNV_UNUSED(fn); LNV_UNUSED(u); *t = 1u; return LNV_OK; }
static void b4sbm_unsub_(LnvModel *m, uint64_t t) { LNV_UNUSED(m); LNV_UNUSED(t); }

static void test_b4_w5_spin_box_binding_destroy_and_props_wheel(void)
{
    static const LnvModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvModelVtbl), b4sbm_get_, b4sbm_set_, b4sbm_sub_, b4sbm_unsub_
    };
    ProFx_ f;
    LnvNode sb = {0};
    B4SbDestroyModel_ dm;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvSubscription sub = {0};
    double val = 0.0;
    LnvEvent wev;

    /* 43#5: TWO_WAY set() destroying SpinBox during sync_props_ must not UAF. */
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
    memset(&dm, 0, sizeof(dm));
    dm.base.vtbl = &k_vtbl;
    dm.ui = f.ui;
    dm.sb = sb;
    bd.model = &dm.base;
    bd.path = "v";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(f.ui, sb, LNV_PROP_VALUE, &bd, &sub));
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 5.0));
    LNV_CHECK(dm.destroyed);
    LNV_CHECK(!lnv_node_is_valid(f.ui, sb));

    /* 43#19: LNV_PROP_MAX via set_float must clamp set_value; wheel 0 and NaN must independently not step or consume. */
    {
        uint32_t wheel_seen = 0u;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, sb, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.root, LNV_UI_EVENT_POINTER_WHEEL, 0u, b4_wheel_seen_, &wheel_seen, NULL));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, sb, LNV_PROP_MAX, 10.0f));
        LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 20.0));
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 10.0) < 1e-9);
        pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 5.0));

        memset(&wev, 0, sizeof(wev));
        wev.type = LNV_EVENT_POINTER_WHEEL;
        wev.u.pointer.x = 20.0f;
        wev.u.pointer.y = 16.0f;
        wev.u.pointer.wheel_y = 0.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &wev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 2000000LL);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 5.0) < 1e-9);
        LNV_CHECK_EQ_U64(wheel_seen, 1u);

        wev.u.pointer.wheel_y = NAN;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &wev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 3000000LL);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 5.0) < 1e-9);
        LNV_CHECK_EQ_U64(wheel_seen, 2u);

        wev.u.pointer.wheel_y = 1.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &wev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 4000000LL);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &val));
        LNV_CHECK(fabs(val - 6.0) < 1e-9);
        LNV_CHECK_EQ_U64(wheel_seen, 2u);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void b4_toast_close_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*cnt)++;
}

static void test_b4_w10_toast_virtual_clock_timeout(void)
{
    ProFx_ f;
    LnvNode toast = {0};
    LnvToastDesc d = lnv_toast_desc_default();
    uint64_t tid = 0u;
    uint32_t closes = 0u;

    /* Case 1: pushed before the very first frame with large monotonic clock must last full duration. */
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, toast));
    LNV_CHECK_OK(lnv_node_on(f.ui, toast, LNV_UI_EVENT_CLOSE, 0u, b4_toast_close_, &closes, NULL));
    d.message_utf8 = "first";
    d.duration_ms = 500u;
    d.live_region = LNV_LIVE_OFF;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &tid));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 100000000000LL);
    LNV_CHECK_EQ_U64(closes, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 100400000000LL);
    LNV_CHECK_EQ_U64(closes, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 100600000000LL);
    LNV_CHECK_EQ_U64(closes, 1u);

    /* Case 2: pushed after 10s idle gap must still display for the full 4s duration. */
    pro_step_frame_(f.ui, 400.0f, 300.0f, 101000000000LL);
    d.message_utf8 = "idle4s";
    d.duration_ms = 4000u;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &d, &tid));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 111000000000LL);
    LNV_CHECK_EQ_U64(closes, 1u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 114500000000LL);
    LNV_CHECK_EQ_U64(closes, 1u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, 115500000000LL);
    LNV_CHECK_EQ_U64(closes, 2u);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_w13_combo_box_escape_clamps_pre_open(void)
{
    static const char *const k5[5] = {"A", "B", "C", "D", "E"};
    static const char *const k2[2] = {"X", "Y"};
    ProFx_ f;
    LnvNode cb = {0};
    LnvValue v;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k5, 5u));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 4));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k2, 2u));
    ds_push_key_(f.ui, LNV_KEY_ESCAPE, 0u, 2000000LL);
    LNV_CHECK_OK(lnv_node_get(f.ui, cb, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK(v.type == LNV_VALUE_INT32 && v.u.i >= -1 && v.u.i < 2);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void b4_p2_change_cnt_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*cnt)++;
}

typedef struct B4P2ListModel_ {
    LnvListModel base;
    uint32_t count;
    LnvListModelChangedFn cb;
    void *cb_user;
} B4P2ListModel_;

static uint32_t b4_p2_lm_count_(const LnvListModel *m)
{
    return ((const B4P2ListModel_ *)m)->count;
}
static uint64_t b4_p2_lm_key_(const LnvListModel *m, uint32_t i)
{
    LNV_UNUSED(m);
    return (uint64_t)i + 1ull;
}
static LnvResult b4_p2_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_tok)
{
    B4P2ListModel_ *lm = (B4P2ListModel_ *)m;
    lm->cb = fn;
    lm->cb_user = user;
    if (out_tok != NULL) *out_tok = 1ull;
    return LNV_OK;
}
static void b4_p2_lm_unsub_(LnvListModel *m, uint64_t tok)
{
    B4P2ListModel_ *lm = (B4P2ListModel_ *)m;
    LNV_UNUSED(tok);
    lm->cb = NULL;
    lm->cb_user = NULL;
}

typedef struct B4P2TreeModel_ {
    LnvTreeModel base;
    uint32_t root_count;
    uint64_t roots[4];
    LnvTreeModelChangedFn cb;
    void *cb_user;
} B4P2TreeModel_;

static uint32_t b4_p2_tm_child_count_(const LnvTreeModel *m, uint64_t parent)
{
    return parent == 0ull ? ((const B4P2TreeModel_ *)m)->root_count : 0u;
}
static uint64_t b4_p2_tm_child_id_(const LnvTreeModel *m, uint64_t parent, uint32_t idx)
{
    const B4P2TreeModel_ *tm = (const B4P2TreeModel_ *)m;
    return (parent == 0ull && idx < tm->root_count) ? tm->roots[idx] : 0ull;
}
static bool b4_p2_tm_has_children_(const LnvTreeModel *m, uint64_t nid)
{
    return nid == 0ull && ((const B4P2TreeModel_ *)m)->root_count > 0u;
}
static LnvResult b4_p2_tm_sub_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_tok)
{
    B4P2TreeModel_ *tm = (B4P2TreeModel_ *)m;
    tm->cb = fn;
    tm->cb_user = user;
    if (out_tok != NULL) *out_tok = 1ull;
    return LNV_OK;
}
static void b4_p2_tm_unsub_(LnvTreeModel *m, uint64_t tok)
{
    B4P2TreeModel_ *tm = (B4P2TreeModel_ *)m;
    LNV_UNUSED(tok);
    tm->cb = NULL;
    tm->cb_user = NULL;
}

typedef struct B4P2FailAlloc_ {
    const LnvAllocator *inner;
    int64_t fail_after;
} B4P2FailAlloc_;

static void *b4_p2_fa_alloc_(void *user, size_t size, size_t align)
{
    B4P2FailAlloc_ *fa = (B4P2FailAlloc_ *)user;
    if (fa->fail_after >= 0) {
        if (fa->fail_after == 0) return NULL;
        fa->fail_after--;
    }
    return fa->inner->alloc(fa->inner->user, size, align);
}
static void *b4_p2_fa_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    B4P2FailAlloc_ *fa = (B4P2FailAlloc_ *)user;
    return fa->inner->realloc(fa->inner->user, ptr, old_size, new_size, align);
}
static void b4_p2_fa_free_(void *user, void *ptr, size_t size, size_t align)
{
    B4P2FailAlloc_ *fa = (B4P2FailAlloc_ *)user;
    fa->inner->free(fa->inner->user, ptr, size, align);
}

static void test_b4_p2_rich_text_oom(void)
{
    /* 43#3: OOM on 2nd span text frees full allocated array size (no size mismatch panic). */
    LnvTrackingAllocator tr;
    B4P2FailAlloc_ fa;
    LnvAllocator al = { (uint32_t)sizeof(LnvAllocator), b4_p2_fa_alloc_, b4_p2_fa_realloc_, b4_p2_fa_free_, &fa };
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvNode rt = {0};
    LnvRichTextSpan sp[2];
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    fa.inner = &tr.iface;
    fa.fail_after = -1;
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_widget_rich_text(ui));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), rt));
    memset(sp, 0, sizeof(sp));
    sp[0].text_utf8 = "first"; sp[0].text_len = 5u;
    sp[1].text_utf8 = "second"; sp[1].text_len = 6u;
    /* Fail on 4th alloc (0=plain, 1=spans array, 2=span0, 3=span1). */
    fa.fail_after = 3;
    LNV_CHECK_EQ_INT(lnv_rich_text_set_spans(ui, rt, sp, 2u), LNV_ERR_OUT_OF_MEMORY);
    fa.fail_after = -1;
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats tstats;
        lnv_tracking_allocator_stats(&tr, &tstats);
        LNV_CHECK_EQ_U64(tstats.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

static void test_b4_p2_rich_text_grapheme_select(void)
{
    /* 43#14: Shift+Right on ZWJ emoji selects entire grapheme cluster (11 bytes). */
    static const char k_zwj[] = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9";
    ProFx_ f;
    LnvNode rt = {0};
    LnvRichTextSpan sp;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, rt));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, rt, LNV_PROP_SELECTABLE, true));
    memset(&sp, 0, sizeof(sp));
    sp.text_utf8 = k_zwj;
    sp.text_len = (uint32_t)sizeof(k_zwj) - 1u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, &sp, 1u));
    pro_step_frame_(f.ui, 400.0f, 100.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, rt, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, LNV_KEY_RIGHT, LNV_MOD_SHIFT, 2000000LL);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(rt), &info));
    LNV_CHECK(info.has_text_selection);
    LNV_CHECK_EQ_U64(info.text_sel_start, 0u);
    LNV_CHECK_EQ_U64(info.text_sel_end, (uint64_t)(sizeof(k_zwj) - 1u));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_p2_set_model_vtbl_size(void)
{
    /* 43#8: TableView and ComboBox reject truncated LnvListModelVtbl. */
    ProFx_ f;
    LnvNode tv = {0}, cb = {0};
    LnvListModelVtbl bad_vtbl;
    LnvListModel bad_model;
    memset(&bad_vtbl, 0, sizeof(bad_vtbl));
    bad_vtbl.size = 4u;
    bad_model.vtbl = &bad_vtbl;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_table_view_set_model(f.ui, tv, &bad_model), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_combo_box_set_model(f.ui, cb, &bad_model, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_p2_table_shift_columns_and_semantics(void)
{
    static const LnvListModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvListModelVtbl), b4_p2_lm_count_, b4_p2_lm_key_, NULL, NULL, b4_p2_lm_sub_, b4_p2_lm_unsub_
    };
    ProFx_ f;
    LnvNode tv = {0};
    B4P2ListModel_ lm;
    LnvTableColumnDesc cols[2];
    LnvListChange ch;
    uint32_t sel_rows[4];
    uint32_t sel_tot = 0u, n_kids = 0u;
    LnvSemanticId kids[8];
    LnvSemanticInfo ti = lnv_semantic_info_init();
    LnvSemanticInfo ri = lnv_semantic_info_init();
    LnvEvent pe;
    LnvTableColumnState cstates[2];
    uint32_t ctot = 0u;

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &k_vtbl;
    lm.count = 10u;
    memset(cols, 0, sizeof(cols));
    cols[0].size = (uint32_t)sizeof(LnvTableColumnDesc); cols[0].column_id = 1u; cols[0].title_utf8 = "A"; cols[0].width_dip = 100.0f; cols[0].resizable = true;
    cols[1].size = (uint32_t)sizeof(LnvTableColumnDesc); cols[1].column_id = 2u; cols[1].title_utf8 = "B"; cols[1].width_dip = 120.0f; cols[1].resizable = true;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tv));
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 2u));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tv, &lm.base));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 1000000LL);

    /* 43#11: Select row 2, insert 3 rows at 0, press Down -> row 6 selected. */
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tv, 2u, true));
    lm.count = 13u;
    memset(&ch, 0, sizeof(ch));
    ch.kind = LNV_LIST_CHANGE_INSERT; ch.index = 0u; ch.count = 3u;
    if (lm.cb != NULL) lm.cb(lm.cb_user, &ch);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    ds_push_key_(f.ui, LNV_KEY_DOWN, 0u, 2000000LL);
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tv, sel_rows, 4u, &sel_tot));
    LNV_CHECK_EQ_U64(sel_tot, 1u);
    LNV_CHECK_EQ_U64(sel_rows[0], 6u);

    /* 43#18 TableView semantics: set_size + virtual TABLE_ROW children + selected state. */
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tv), &ti));
    LNV_CHECK_EQ_U64(ti.set_size, 13u);
    n_kids = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(tv), kids, 8u);
    LNV_CHECK(n_kids > 0u);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &ri));
    LNV_CHECK_EQ_U64(ri.base.role, LNV_ROLE_TABLE_ROW);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(f.ui).sub_id, 7u);

    /* 43#21: set_columns and set_column_states cancel active resize drag after frame starts drag. */
    memset(&pe, 0, sizeof(pe));
    pe.type = LNV_EVENT_POINTER_DOWN; pe.timestamp_ns = 10000000LL;
    pe.u.pointer.pointer_id = 1u; pe.u.pointer.button = LNV_BUTTON_LEFT;
    pe.u.pointer.x = 100.0f; pe.u.pointer.y = 10.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 10000000LL);
    cols[0].width_dip = 80.0f;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tv, cols, 2u));
    pe.type = LNV_EVENT_POINTER_MOVE; pe.timestamp_ns = 11000000LL; pe.u.pointer.x = 200.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 11000000LL);
    pe.type = LNV_EVENT_POINTER_UP; pe.timestamp_ns = 12000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 12000000LL);
    LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, cstates, 2u, &ctot));
    LNV_CHECK(fabsf(cstates[0].width_dip - 80.0f) < 0.01f);

    /* Same check for set_column_states. */
    pe.type = LNV_EVENT_POINTER_DOWN; pe.timestamp_ns = 13000000LL; pe.u.pointer.x = 80.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 13000000LL);
    cstates[0].width_dip = 95.0f;
    LNV_CHECK_OK(lnv_table_view_set_column_states(f.ui, tv, cstates, 2u));
    pe.type = LNV_EVENT_POINTER_MOVE; pe.timestamp_ns = 14000000LL; pe.u.pointer.x = 210.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 14000000LL);
    pe.type = LNV_EVENT_POINTER_UP; pe.timestamp_ns = 15000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
    pro_step_frame_(f.ui, 400.0f, 200.0f, 15000000LL);
    LNV_CHECK_OK(lnv_table_view_get_column_states(f.ui, tv, cstates, 2u, &ctot));
    LNV_CHECK(fabsf(cstates[0].width_dip - 95.0f) < 0.01f);

    /* PR #390 review #4: semantic DESELECT must emit SELECTION_CHANGE with full non-NULL args. */
    {
        EvArgsCap_ tc;
        memset(&tc, 0, sizeof(tc));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_MULTIPLE));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tv, 1u, true));
        LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_SELECTION_CHANGE, 0u, ev_cap_sel_, &tc, NULL));
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(tv, 2u), LNV_SEM_ACTION_DESELECT, NULL));
        LNV_CHECK_EQ_U64(tc.sel_calls, 1u);
        LNV_CHECK(tc.sel_had_args);
        LNV_CHECK_EQ_U64(tc.sel_primary, LNV_LIST_NO_INDEX);
        LNV_CHECK_EQ_U64(tc.sel_count, 0u);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_p2_tree_dirty_semantics(void)
{
    /* 43#12: Removing root 0 and immediately calling semantic_info(sub 1) rebuilds stale rows. */
    static const LnvTreeModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvTreeModelVtbl), b4_p2_tm_child_count_, b4_p2_tm_child_id_,
        b4_p2_tm_has_children_, NULL, b4_p2_tm_sub_, b4_p2_tm_unsub_
    };
    ProFx_ f;
    LnvNode tv = {0};
    B4P2TreeModel_ tm;
    LnvTreeChange ch;
    LnvSemanticInfo info = lnv_semantic_info_init();

    memset(&tm, 0, sizeof(tm));
    tm.base.vtbl = &k_vtbl;
    tm.root_count = 2u; tm.roots[0] = 10ull; tm.roots[1] = 20ull;
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tv));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 20ull, true));
    /* Remove root 0 (id 10) without stepping layout; sub 1 must now be node 20 (selected),
     * focused semantic ID must update to sub 1 (not stale sub 2), and hit_test on old row 1 must return 0. */
    tm.root_count = 1u; tm.roots[0] = 20ull;
    memset(&ch, 0, sizeof(ch));
    ch.kind = LNV_TREE_CHANGE_RESET;
    if (tm.cb != NULL) tm.cb(tm.cb_user, &ch);
    {
        LnvSemanticId fid = lnv_ui_semantic_focused(f.ui);
        LnvSemanticId hit = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(20.0f, 40.0f));
        LNV_CHECK_EQ_U64(fid.node.id, tv.id);
        LNV_CHECK_EQ_U64(fid.sub_id, 1u);
        LNV_CHECK(!(hit.node.id == tv.id && hit.sub_id == 2u));
    }
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(tv, 1u), &info));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_SELECTED) != 0u);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_p2_text_preedit_cap_and_noop(void)
{
    ProFx_ f;
    LnvNode tf = {0}, ta = {0};
    LnvEvent ev;
    char *huge = (char *)malloc(65537u);
    uint32_t changes = 0u;
    LnvTextRange rng = { 3u, 3u };
    LNV_REQUIRE(huge != NULL);
    memset(huge, 'a', 65536u);
    huge[65536u] = '\0';

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);

    /* 43#20 + 43#15 on TextField (process frames and assert preedit text/cursor). */
    {
        char pbuf[64];
        int32_t pcur = -1;
        LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_EDITING;
        ev.timestamp_ns = 2000000LL;
        ev.u.editing.text = huge;
        ev.u.editing.cursor = 0;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 2000000LL);
        LNV_CHECK_EQ_U64(lnv_text_field_preedit_for_test_(f.ui, tf, pbuf, sizeof(pbuf), &pcur), 0u);

        ev.timestamp_ns = 3000000LL;
        ev.u.editing.text = "ab";
        ev.u.editing.cursor = 1;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 3000000LL);
        LNV_CHECK_EQ_U64(lnv_text_field_preedit_for_test_(f.ui, tf, pbuf, sizeof(pbuf), &pcur), 2u);
        LNV_CHECK(strcmp(pbuf, "ab") == 0);
        LNV_CHECK_EQ_INT(pcur, 1);

        LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "hello"));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 4000000LL);
        LNV_CHECK_EQ_U64(lnv_text_field_preedit_for_test_(f.ui, tf, pbuf, sizeof(pbuf), &pcur), 0u);
    }

    /* 43#20 + 43#15 + 43#24 on TextArea (process frames and assert preedit text/cursor). */
    {
        char pbuf[64];
        int32_t pcur = -1;
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, ta, LNV_PROP_MAX_LENGTH, 3));
        LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, (LnvTextRange){0u, 0u}, "abc", 3u));
        LNV_CHECK_OK(lnv_node_on(f.ui, ta, LNV_UI_EVENT_CHANGE, 0u, b4_p2_change_cnt_, &changes, NULL));

        ev.timestamp_ns = 5000000LL;
        ev.u.editing.text = huge;
        ev.u.editing.cursor = 0;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 5000000LL);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 0u);

        ev.timestamp_ns = 6000000LL;
        ev.u.editing.text = "zz";
        ev.u.editing.cursor = 1;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 6000000LL);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 2u);
        LNV_CHECK(strcmp(pbuf, "zz") == 0);
        LNV_CHECK_EQ_INT(pcur, 1);

        LNV_CHECK_OK(lnv_text_area_replace_range(f.ui, ta, rng, "x", 1u));
        LNV_CHECK_EQ_U64(changes, 0u);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 0u);

        /* Also confirm set_selection clears active preedit on TextArea. */
        ev.timestamp_ns = 7000000LL;
        ev.u.editing.text = "qq";
        ev.u.editing.cursor = 2;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 7000000LL);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 2u);
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, (LnvTextRange){0u, 1u}));
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 0u);

        /* Undo and redo clear active preedit on TextArea. */
        ev.timestamp_ns = 8000000LL;
        ev.u.editing.text = "uu";
        ev.u.editing.cursor = 1;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 8000000LL);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 2u);
        (void)lnv_text_area_undo(f.ui, ta);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 0u);

        ev.timestamp_ns = 9000000LL;
        ev.u.editing.text = "rr";
        ev.u.editing.cursor = 1;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 9000000LL);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 2u);
        (void)lnv_text_area_redo(f.ui, ta);
        LNV_CHECK_EQ_U64(lnv_text_area_preedit_for_test_(f.ui, ta, pbuf, sizeof(pbuf), &pcur), 0u);
    }

    free(huge);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_b4_p2_property_grid_and_toast_and_combo(void)
{
    ProFx_ f;
    LnvNode toast = {0}, cb = {0}, pg = {0}, btn = {0};
    LnvToastDesc td = lnv_toast_desc_default();
    Pr338AnnRec_ rec;
    char msg[1501];
    uint64_t tid = 0ull;
    const char *items[3] = { "alpha", "beta", "gamma" };
    LnvSemanticId fsid;
    LnvPropertySource *src = NULL;

    memset(&rec, 0, sizeof(rec));
    memset(msg, 'm', 1500u);
    msg[1500u] = '\0';

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, pr338_sem_obs_, &rec));

    /* 43#22: 1500 B toast message emits a truncated live-region announcement instead of dropping. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, toast));
    td.message_utf8 = msg;
    td.live_region = LNV_LIVE_POLITE;
    LNV_CHECK_OK(lnv_toast_host_push(f.ui, toast, &td, &tid));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 1000000LL);
    LNV_CHECK(rec.count >= 1u);

    /* 43#18: Editable ComboBox reports highlighted dropdown item even when child TextField owns focus. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, true));
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, items, 3u));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 2000000LL);
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 3000000LL);
    {
        uint32_t row_va = UINT32_MAX;
        LNV_CHECK(lnv_wcb_row_v_align_for_test_(f.ui, cb, &row_va));
        LNV_CHECK_EQ_U64(row_va, LNV_PROP_V_ALIGN_CENTER);
    }
    ds_push_key_(f.ui, LNV_KEY_DOWN, 0u, 4000000LL);
    fsid = lnv_ui_semantic_focused(f.ui);
    LNV_CHECK(fsid.node.id == cb.id && fsid.sub_id >= 1u);

    /* 43#17: PropertyGrid tracks active editor across row rebuilds and closes it when filtered out. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, btn, LNV_PROP_OPACITY, 0.5f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, btn));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, pg));
    LNV_CHECK_OK(lnv_property_source_from_ui_node(f.ui, btn, &src));
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, src));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_FILTER_TEXT, "opacity"));
    pro_step_frame_(f.ui, 400.0f, 300.0f, 10000000LL);
    {
        LnvRect pb = lnv_node_window_bounds(f.ui, pg);
        LnvEvent pe;
        uint32_t ed_prop = 0u, ed_row = 0u, vis = 0u, ri;
        int32_t op_row = -1;
        LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
        for (ri = 0u; ri < vis; ++ri) {
            LnvPropertyEntry ent;
            bool is_grp = false;
            if (lnv_property_grid_get_visible_entry(f.ui, pg, ri, &ent, &is_grp) == LNV_OK &&
                !is_grp && ent.id == LNV_PROP_OPACITY) {
                op_row = (int32_t)ri;
                break;
            }
        }
        LNV_REQUIRE(op_row >= 0);
        memset(&pe, 0, sizeof(pe));
        pe.type = LNV_EVENT_POINTER_DOWN;
        pe.timestamp_ns = 11000000LL;
        pe.u.pointer.pointer_id = 1u;
        pe.u.pointer.button = LNV_BUTTON_LEFT;
        pe.u.pointer.clicks = 1u;
        pe.u.pointer.x = pb.x + pb.w * 0.72f;
        pe.u.pointer.y = pb.y + ((float)op_row + 0.5f) * 28.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
        pe.type = LNV_EVENT_POINTER_UP;
        pe.timestamp_ns = 11100000LL;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 11100000LL);
        LNV_REQUIRE(lnv_wpg_active_editor_for_test_(f.ui, pg, &ed_prop, &ed_row));
        LNV_CHECK_EQ_U64(ed_prop, LNV_PROP_OPACITY);
        LNV_CHECK_EQ_U64(ed_row, (uint32_t)op_row);

        /* Clearing filter moves opacity to a different row; editor must follow editor_prop_id. */
        LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_FILTER_TEXT, ""));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 12000000LL);
        LNV_CHECK(lnv_wpg_active_editor_for_test_(f.ui, pg, &ed_prop, &ed_row));
        LNV_CHECK_EQ_U64(ed_prop, LNV_PROP_OPACITY);
        LNV_CHECK(ed_row != (uint32_t)op_row);

        /* Filtering opacity out must close the active editor cleanly. */
        LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_FILTER_TEXT, "no_such_prop_xyz"));
        pro_step_frame_(f.ui, 400.0f, 300.0f, 13000000LL);
        LNV_CHECK(!lnv_wpg_active_editor_for_test_(f.ui, pg, &ed_prop, &ed_row));
    }

    /* 43#23: PropertyGrid float formatting is locale-independent ('.', never ','). */
    {
        char fbuf[64];
        LnvValue fv;
        const char *old_loc = setlocale(LC_NUMERIC, NULL);
        char saved_loc[64];
        const char *cands[3] = { "de_DE.UTF-8", "fr_FR.UTF-8", "German_Germany.1252" };
        size_t ci;
        saved_loc[0] = '\0';
        if (old_loc != NULL) snprintf(saved_loc, sizeof(saved_loc), "%s", old_loc);
        memset(&fv, 0, sizeof(fv));
        fv.type = LNV_VALUE_FLOAT;
        fv.u.f = 0.5f;
        lnv_wpg_format_value_for_test_(&fv, fbuf, sizeof(fbuf));
        LNV_CHECK(strcmp(fbuf, "0.5") == 0);
        for (ci = 0u; ci < 3u; ++ci) {
            if (setlocale(LC_NUMERIC, cands[ci]) != NULL) {
                lnv_wpg_format_value_for_test_(&fv, fbuf, sizeof(fbuf));
                LNV_CHECK(strcmp(fbuf, "0.5") == 0);
                LNV_CHECK(strchr(fbuf, ',') == NULL);
                break;
            }
        }
        if (saved_loc[0] != '\0') (void)setlocale(LC_NUMERIC, saved_loc);
    }

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    lnv_property_source_destroy(src);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== Round 083: Branch 1 failing regression tests (58-rfc-vs-code.md) ======================= */

typedef struct ScanListModel_ {
    LnvListModel base;
    uint32_t count;
} ScanListModel_;

static uint32_t scan_list_count_(const LnvListModel *m) { return ((const ScanListModel_ *)m)->count; }
static uint64_t scan_list_key_(const LnvListModel *m, uint32_t idx) { LNV_UNUSED(m); return (uint64_t)idx + 1ull; }
static uint32_t scan_list_idx_of_key_(const LnvListModel *m, uint64_t key)
{
    const ScanListModel_ *sm = (const ScanListModel_ *)m;
    if (key == 0ull || key > (uint64_t)sm->count) return LNV_LIST_NO_INDEX;
    return (uint32_t)(key - 1ull);
}

static LnvResult scan_list_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_tok)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(user);
    if (out_tok != NULL) *out_tok = 1ull;
    return LNV_OK;
}
static void scan_list_unsub_(LnvListModel *m, uint64_t tok)
{
    LNV_UNUSED(m); LNV_UNUSED(tok);
}

static const LnvListModelVtbl g_scan_list_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    scan_list_count_, scan_list_key_, NULL, scan_list_idx_of_key_, scan_list_sub_, scan_list_unsub_,
};

static LnvResult scan_create_text_item_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out_node)
{
    LNV_UNUSED(vt);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void scan_bind_list_item_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *user)
{
    char buf[32];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    (void)snprintf(buf, sizeof(buf), "Row %u", idx);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

static LnvResult scan_create_tbl_cell_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out_node)
{
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void scan_bind_tbl_cell_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t col_id,
                                void *user)
{
    char buf[32];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    (void)snprintf(buf, sizeof(buf), "R%uC%u", row, col_id);
    (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, buf);
}

typedef struct ScanTreeModel_ {
    LnvTreeModel base;
    uint32_t root_count;
} ScanTreeModel_;

static uint32_t scan_tree_cc_(const LnvTreeModel *m, uint64_t pid)
{
    const ScanTreeModel_ *tm = (const ScanTreeModel_ *)m;
    return (pid == LNV_TREE_ROOT_ID) ? tm->root_count : 0u;
}
static uint64_t scan_tree_cid_(const LnvTreeModel *m, uint64_t pid, uint32_t idx)
{
    LNV_UNUSED(m);
    return (pid == LNV_TREE_ROOT_ID) ? ((uint64_t)idx + 1ull) : 0ull;
}
static bool scan_tree_has_ch_(const LnvTreeModel *m, uint64_t nid) { LNV_UNUSED(m); LNV_UNUSED(nid); return false; }

static const LnvTreeModelVtbl g_scan_tree_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl),
    scan_tree_cc_, scan_tree_cid_, scan_tree_has_ch_, NULL, NULL, NULL,
};

static void scan_bind_tree_item_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t nid,
                                 uint32_t depth, bool expanded, bool has_ch, void *user)
{
    char buf[32];
    LNV_UNUSED(m); LNV_UNUSED(depth); LNV_UNUSED(expanded); LNV_UNUSED(has_ch); LNV_UNUSED(user);
    (void)snprintf(buf, sizeof(buf), "Node %llu", (unsigned long long)nid);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

typedef struct ScanPropSource_ {
    LnvPropertySource base;
    uint32_t count;
    bool flag;
    int32_t num;
    char text[64];
} ScanPropSource_;

static uint32_t scan_pg_count_(const LnvPropertySource *s) { return ((const ScanPropSource_ *)s)->count; }

static LnvResult scan_pg_describe_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    memset(out, 0, sizeof(*out));
    out->id = idx + 1u;
    if (idx == 0u) {
        out->name_utf8 = "enabled";
        out->group_utf8 = "General";
        out->type = LNV_VALUE_BOOL;
    } else if (idx == 1u) {
        out->name_utf8 = "count";
        out->group_utf8 = "General";
        out->type = LNV_VALUE_INT32;
        out->min_value = 0.0;
        out->max_value = 100.0;
    } else {
        out->name_utf8 = "label";
        out->group_utf8 = "Appearance";
        out->type = LNV_VALUE_STRING;
    }
    return LNV_OK;
}

static LnvResult scan_pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const ScanPropSource_ *ps = (const ScanPropSource_ *)s;
    memset(out, 0, sizeof(*out));
    if (id == 1u) {
        out->type = LNV_VALUE_BOOL;
        out->u.b = ps->flag;
    } else if (id == 2u) {
        out->type = LNV_VALUE_INT32;
        out->u.i = ps->num;
    } else {
        out->type = LNV_VALUE_STRING;
        out->u.str.ptr = ps->text;
        out->u.str.len = strlen(ps->text);
    }
    return LNV_OK;
}

static LnvResult scan_pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *val)
{
    ScanPropSource_ *ps = (ScanPropSource_ *)s;
    if (id == 1u && val->type == LNV_VALUE_BOOL) {
        ps->flag = val->u.b;
        return LNV_OK;
    }
    if (id == 2u && val->type == LNV_VALUE_INT32) {
        ps->num = val->u.i;
        return LNV_OK;
    }
    if (id == 3u && val->type == LNV_VALUE_STRING && val->u.str.ptr != NULL) {
        size_t n = val->u.str.len < sizeof(ps->text) - 1u ? val->u.str.len : sizeof(ps->text) - 1u;
        memcpy(ps->text, val->u.str.ptr, n);
        ps->text[n] = '\0';
        return LNV_OK;
    }
    return LNV_ERR_INVALID_ARGUMENT;
}

static const LnvPropertySourceVtbl g_scan_pg_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    scan_pg_count_, scan_pg_describe_, scan_pg_get_, scan_pg_set_,
};

typedef struct ScanScrollLog_ {
    uint32_t count;
    uint32_t null_args;
    LnvVec2 last_offset;
    LnvVec2 last_delta;
} ScanScrollLog_;

static void scan_on_scroll_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ScanScrollLog_ *log = (ScanScrollLog_ *)user;
    LNV_UNUSED(ui);
    log->count++;
    if (ev->args == NULL) {
        log->null_args++;
    } else {
        const LnvScrollEventArgs *sa = (const LnvScrollEventArgs *)ev->args;
        log->last_offset = sa->offset;
        log->last_delta = sa->delta;
    }
}

static void scan_push_wheel_(LnvUi *ui, float x, float y, float wx, float wy, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_x = wx;
    ev.u.pointer.wheel_y = wy;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    pro_step_frame_(ui, 600.0f, 500.0f, ts);
}

static void scan_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    ev.timestamp_ns = ts + 1000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    pro_step_frame_(ui, 600.0f, 500.0f, ts + 2000LL);
}

static void scan_push_ptr_(LnvUi *ui, LnvEventType t, float x, float y, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = t;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    pro_step_frame_(ui, 600.0f, 500.0f, ts);
}

static LnvVec2 scan_get_scroll_(const LnvUi *ui, LnvNode n)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, n, LNV_PROP_SCROLL_OFFSET, &v) == LNV_OK && v.type == LNV_VALUE_POINT) {
        return v.u.vec2;
    }
    return lnv_vec2(0.0f, 0.0f);
}

static void scan_set_scroll_(LnvUi *ui, LnvNode n, float x, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(x, y);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_SCROLL_OFFSET, &v));
}

static bool scan_tree_all_have_ch_(const LnvTreeModel *m, uint64_t nid)
{
    LNV_UNUSED(m);
    LNV_UNUSED(nid);
    return true;
}

static const LnvTreeModelVtbl g_scan_open_tree_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl),
    scan_tree_cc_, scan_tree_cid_, scan_tree_all_have_ch_, NULL, NULL, NULL,
};

/* Rows that begin at the right begin beside the scrollbar, and so does what opens them. */
static void test_tree_rtl_opens_beside_the_bar(void)
{
    static const struct { uint32_t rows; float x; bool opens; } at[] = {
        {30u, 216.0f, false}, {30u, 203.0f, true}, {30u, 187.0f, true}, {30u, 185.0f, false},
        {2u, 216.0f, false}, {2u, 213.0f, true}, {2u, 195.0f, true}, {2u, 193.0f, false},
    };
    size_t i;
    for (i = 0u; i < sizeof(at) / sizeof(at[0]); ++i) {
        ProFx_ f;
        LnvNode tv = {0};
        ScanTreeModel_ tm;
        LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
        bool open = false;
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.root, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(220.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
        tm.base.vtbl = &g_scan_open_tree_vtbl_;
        tm.root_count = at[i].rows;
        tdel.create_item = scan_create_text_item_;
        tdel.bind_item = scan_bind_tree_item_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &tdel));
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tv));
        pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);
        {
            LnvRect b = lnv_node_window_bounds(f.ui, tv);
            scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, b.x + at[i].x, b.y + 14.0f, 2000000LL);
            scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, b.x + at[i].x, b.y + 14.0f, 3000000LL);
        }
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, tv, 1ull, &open));
        if (open != at[i].opens) (void)printf("  case %u\n", (unsigned)i);
        LNV_CHECK(open == at[i].opens);
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
        pro_fx_destroy_(&f);
    }
}

/* N1: TreeView and TableView clip children to bounds; TableView clips rows below sticky header. */
static void test_scan_n1_tree_table_clip_and_header_hit(void)
{
    ProFx_ f;
    LnvNode abs = {0}, tv = {0}, tbl = {0};
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    LnvTreeViewDelegate tdel;
    LnvTableCellDelegate cdel;
    LnvTableColumnDesc col;
    LnvValue cv;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &abs));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, abs));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_LEFT, lnv_length(20.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_TOP, lnv_length(50.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length(220.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length(120.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 30u;
    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = scan_create_text_item_;
    tdel.bind_item = scan_bind_tree_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tv));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_LEFT, lnv_length(260.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_TOP, lnv_length(50.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length(300.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length(150.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_HEADER_HEIGHT, 30.0f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, tbl, LNV_PROP_SHOW_HEADER, true));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 30u;
    col = lnv_table_column_desc_default();
    col.column_id = 1u;
    col.title_utf8 = "Name";
    col.width_dip = 240.0f;
    cdel = lnv_table_cell_delegate_default();
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, &col, 1u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tbl));

    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    /* Theme default clip must be true on both TreeView and TableView. */
    memset(&cv, 0, sizeof(cv));
    LNV_CHECK_OK(lnv_node_get(f.ui, tv, LNV_PROP_CLIP, &cv));
    LNV_CHECK(cv.type == LNV_VALUE_BOOL && cv.u.b == true);
    memset(&cv, 0, sizeof(cv));
    LNV_CHECK_OK(lnv_node_get(f.ui, tbl, LNV_PROP_CLIP, &cv));
    LNV_CHECK(cv.type == LNV_VALUE_BOOL && cv.u.b == true);

    /* Scroll TreeView by 48 DIP and TableView by 20 DIP so delegated rows move past top/header. */
    scan_set_scroll_(f.ui, tv, 0.0f, 48.0f);
    scan_set_scroll_(f.ui, tbl, 0.0f, 20.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 2000000LL);

    /* TreeView: hit-testing outside top/bottom must never hit a tree item. */
    {
        LnvNode hit_above = lnv_ui_hit_test(f.ui, lnv_vec2(80.0f, 42.0f));
        LnvNode hit_below = lnv_ui_hit_test(f.ui, lnv_vec2(80.0f, 178.0f));
        LNV_CHECK(hit_above.id != tv.id && !lnv_uiev_is_ancestor_ext_(f.ui, tv, hit_above));
        LNV_CHECK(hit_below.id != tv.id && !lnv_uiev_is_ancestor_ext_(f.ui, tv, hit_below));
    }

    /* TableView: every scanline inside sticky header (y=50..79) must hit table, NEVER a cell child. */
    {
        int y;
        for (y = 51; y < 80; ++y) {
            LnvNode hit = lnv_ui_hit_test(f.ui, lnv_vec2(300.0f, (float)y));
            LNV_CHECK(hit.id == tbl.id);
        }
        LnvNode hit_above = lnv_ui_hit_test(f.ui, lnv_vec2(300.0f, 42.0f));
        LnvNode hit_below = lnv_ui_hit_test(f.ui, lnv_vec2(300.0f, 208.0f));
        LNV_CHECK(hit_above.id != tbl.id && !lnv_uiev_is_ancestor_ext_(f.ui, tbl, hit_above));
        LNV_CHECK(hit_below.id != tbl.id && !lnv_uiev_is_ancestor_ext_(f.ui, tbl, hit_below));
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* #3, #16, N2, N3: wheel scrolling, horizontal wheel direction, and passthrough to outer ScrollView. */
static void test_scan_wheel_dir_and_passthrough(void)
{
    ProFx_ f;
    LnvNode outer = {0}, col_box = {0}, tv = {0}, pg = {0}, tbl = {0}, lv = {0}, tab = {0}, ta = {0};
    LnvNode lv_s = {0}, tbl_s = {0};
    ScanTreeModel_ tm;
    ScanListModel_ lm_big, lm_small;
    ScanPropSource_ ps;
    LnvTreeViewDelegate tdel;
    LnvTableCellDelegate cdel;
    LnvListViewDelegate ldel;
    LnvTableColumnDesc cols[4];
    uint32_t i;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_ui_register_widget_tab_view(f.ui));
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true); /* the wheel moves at once */

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &outer));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_WIDTH, lnv_length(500.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_HEIGHT, lnv_length(400.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, outer));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col_box));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, col_box));

    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = scan_create_text_item_;
    tdel.bind_item = scan_bind_tree_item_;
    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 50u;

    cdel = lnv_table_cell_delegate_default();
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;
    lm_big.base.vtbl = &g_scan_list_vtbl_;
    lm_big.count = 50u;
    lm_small.base.vtbl = &g_scan_list_vtbl_;
    lm_small.count = 3u;

    ldel = lnv_list_view_delegate_default();
    ldel.create_item = scan_create_text_item_;
    ldel.bind_item = scan_bind_list_item_;

    /* TreeView (#3 + N3) */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length(400.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length(140.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, tv));

    /* PropertyGrid (#3 + N3) */
    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_vtbl_;
    ps.count = 3u;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length(400.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length(110.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &ps.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, pg));

    /* Wide TableView (#16 + N3) */
    for (i = 0u; i < 4u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = "Col";
        cols[i].width_dip = 300.0f;
    }
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length(400.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length(140.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, cols, 4u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm_big.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, tbl));

    /* Horizontal ListView (N2) */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_WIDTH, lnv_length(300.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_HEIGHT, lnv_length(60.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, lv, LNV_PROP_ORIENTATION, 0u)); /* horizontal */
    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, 80.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &ldel));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, &lm_big.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, lv));

    /* Small ListView (N3) */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv_s));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv_s, LNV_PROP_WIDTH, lnv_length(300.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv_s, LNV_PROP_HEIGHT, lnv_length(140.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv_s, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv_s, &ldel));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv_s, &lm_small.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, lv_s));

    /* Small TableView (N3) */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl_s));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl_s, LNV_PROP_WIDTH, lnv_length(300.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl_s, LNV_PROP_HEIGHT, lnv_length(140.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl_s, cols, 1u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl_s, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl_s, &lm_small.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, tbl_s));

    /* TabView overflowing tab bar (N2 + N3) */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tab));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tab, LNV_PROP_WIDTH, lnv_length(240.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tab, LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_DP)));
    for (i = 0u; i < 8u; ++i) {
        LnvNode tp = {0};
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &tp));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, tp, LNV_PROP_TAB_VIEW_TITLE, "TabTitleLong"));
        LNV_CHECK_OK(lnv_node_append(f.ui, tab, tp));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, tab));

    /* 1-line TextArea (N3) */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length(300.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, "single line", 11u));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, ta));

    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    /* TreeView vertical wheel moves inner by 48 DIP; outer remains 0. */
    scan_push_wheel_(f.ui, 100.0f, 60.0f, 0.0f, -1.0f, 2000000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tv).y - 48.0f) < 0.5f);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, outer).y) < 0.5f);

    /* TreeView at bottom passes wheel to outer ScrollView. */
    scan_set_scroll_(f.ui, tv, 0.0f, 5000.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 2500000LL);
    scan_push_wheel_(f.ui, 100.0f, 60.0f, 0.0f, -1.0f, 3000000LL);
    LNV_CHECK(scan_get_scroll_(f.ui, outer).y > 1.0f);

    /* PropertyGrid vertical wheel moves inner by 48 DIP; outer stays put. */
    scan_set_scroll_(f.ui, outer, 0.0f, 0.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 3500000LL);
    scan_push_wheel_(f.ui, 100.0f, 180.0f, 0.0f, -1.0f, 4000000LL);
    LNV_CHECK(scan_get_scroll_(f.ui, pg).y > 1.0f);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, outer).y) < 0.5f);

    /* TableView horizontal wheel (+1 = right = +48 DIP). */
    scan_set_scroll_(f.ui, outer, 0.0f, 0.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 4500000LL);
    scan_push_wheel_(f.ui, 100.0f, 300.0f, 1.0f, 0.0f, 5000000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tbl).x - 48.0f) < 0.5f);

    /* Horizontal ListView: wheel_x = +1 MUST increase offset (400 -> 448). */
    scan_set_scroll_(f.ui, outer, 0.0f, 390.0f);
    scan_set_scroll_(f.ui, lv, 400.0f, 0.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 5500000LL);
    {
        LnvRect lb = lnv_node_window_bounds(f.ui, lv);
        scan_push_wheel_(f.ui, lb.x + 20.0f, lb.y + 20.0f, 1.0f, 0.0f, 6000000LL);
        LNV_CHECK(fabsf(scan_get_scroll_(f.ui, lv).x - 448.0f) < 0.5f);
    }

    /* Small ListView & small TableView pass wheel to outer ScrollView (N3). */
    {
        LnvRect b = lnv_node_window_bounds(f.ui, lv_s);
        float before_y = scan_get_scroll_(f.ui, outer).y;
        scan_push_wheel_(f.ui, b.x + 20.0f, b.y + 20.0f, 0.0f, -1.0f, 7000000LL);
        LNV_CHECK(scan_get_scroll_(f.ui, outer).y > before_y + 1.0f);
    }
    {
        LnvRect b = lnv_node_window_bounds(f.ui, tbl_s);
        float before_y;
        scan_set_scroll_(f.ui, outer, 0.0f, 500.0f);
        pro_step_frame_(f.ui, 600.0f, 500.0f, 7500000LL);
        b = lnv_node_window_bounds(f.ui, tbl_s);
        before_y = scan_get_scroll_(f.ui, outer).y;
        scan_push_wheel_(f.ui, b.x + 20.0f, b.y + 50.0f, 0.0f, -1.0f, 8000000LL);
        LNV_CHECK(scan_get_scroll_(f.ui, outer).y > before_y + 1.0f);
    }

    /* TabView horizontal wheel (+1 increases scroll offset); at end passes through. */
    scan_set_scroll_(f.ui, outer, 0.0f, 650.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 8500000LL);
    {
        LnvRect b = lnv_node_window_bounds(f.ui, tab);
        float before_outer_y = scan_get_scroll_(f.ui, outer).y;
        scan_push_wheel_(f.ui, b.x + 20.0f, b.y + 12.0f, 1.0f, 0.0f, 9000000LL);
        LNV_CHECK(fabsf(scan_get_scroll_(f.ui, outer).y - before_outer_y) < 0.5f);
        scan_push_wheel_(f.ui, b.x + 20.0f, b.y + 12.0f, -1.0f, 0.0f, 9100000LL);
        scan_push_wheel_(f.ui, b.x + 20.0f, b.y + 12.0f, -1.0f, 0.0f, 9200000LL);
        LNV_CHECK(scan_get_scroll_(f.ui, outer).y >= before_outer_y);
    }

    /* 1-line TextArea passes vertical wheel to outer ScrollView (N3). */
    scan_set_scroll_(f.ui, outer, 0.0f, 450.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 9500000LL);
    {
        LnvRect b = lnv_node_window_bounds(f.ui, ta);
        float before_y = scan_get_scroll_(f.ui, outer).y;
        scan_push_wheel_(f.ui, b.x + 20.0f, b.y + 10.0f, 0.0f, -1.0f, 10000000LL);
        LNV_CHECK(scan_get_scroll_(f.ui, outer).y > before_y + 1.0f);
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl_s, NULL));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, NULL));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv_s, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* N4: TreeView and TableView draw and drag scrollbars respecting scrollBarVisibility. */
static void test_scan_n4_tree_table_scrollbars(void)
{
    ProFx_ f;
    LnvNode abs = {0}, tv = {0}, tbl = {0};
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    LnvTreeViewDelegate tdel;
    LnvTableCellDelegate cdel;
    LnvTableColumnDesc cols[3];
    uint32_t i;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &abs));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, abs));

    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = scan_create_text_item_;
    tdel.bind_item = scan_bind_tree_item_;
    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 40u;

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_LEFT, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_TOP, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length(240.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length(140.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SCROLL_BAR_VISIBILITY, 0u)); /* auto */
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tv));

    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 40u;
    for (i = 0u; i < 3u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = "Col";
        cols[i].width_dip = 200.0f;
    }
    cdel = lnv_table_cell_delegate_default();
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_LEFT, lnv_length(270.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_TOP, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length(240.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length(170.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_SCROLL_BAR_VISIBILITY, 0u)); /* auto */
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tbl));

    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    /* TreeView auto: dragging vertical scrollbar thumb from top to bottom reaches max scroll. */
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, 246.0f, 22.0f, 2000000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 246.0f, 145.0f, 2100000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, 246.0f, 145.0f, 2200000LL);
    LNV_CHECK(scan_get_scroll_(f.ui, tv).y > 800.0f);

    /* TreeView never: same drag must not scroll. */
    scan_set_scroll_(f.ui, tv, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u)); /* never */
    pro_step_frame_(f.ui, 600.0f, 500.0f, 3000000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, 246.0f, 22.0f, 3100000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 246.0f, 145.0f, 3200000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, 246.0f, 145.0f, 3300000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tv).y) < 0.5f);

    /* TableView auto: dragging vertical scrollbar reaches bottom; dragging horizontal reaches right. */
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, 506.0f, 50.0f, 4000000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 506.0f, 170.0f, 4100000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, 506.0f, 170.0f, 4200000LL);
    LNV_CHECK(scan_get_scroll_(f.ui, tbl).y > 800.0f);

    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, 290.0f, 176.0f, 4500000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 495.0f, 176.0f, 4600000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, 495.0f, 176.0f, 4700000LL);
    LNV_CHECK(scan_get_scroll_(f.ui, tbl).x > 250.0f);

    /* TableView never: drag does not scroll. */
    scan_set_scroll_(f.ui, tbl, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u)); /* never */
    pro_step_frame_(f.ui, 600.0f, 500.0f, 5000000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, 506.0f, 50.0f, 5100000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 506.0f, 170.0f, 5200000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, 506.0f, 170.0f, 5300000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tbl).y) < 0.5f);

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static LnvNode scan_find_cell_(const LnvUi *ui, LnvNode table, const char *text)
{
    LnvNode ch = lnv_node_first_child(ui, table);
    while (ch.id != 0u) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        if (lnv_node_get(ui, ch, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL &&
            v.u.str.len == strlen(text) && memcmp(v.u.str.ptr, text, v.u.str.len) == 0) {
            return ch;
        }
        ch = lnv_node_next_sibling(ui, ch);
    }
    return ch;
}

/* The scrollbars leave room for the columns: in both directions the first column starts beside the vertical one, a
 * column reached with the keyboard is not hidden by it, and in a right-to-left table the horizontal thumb and the wheel
 * go the way the content goes. */
static void test_scan_table_scrollbars_and_columns(void)
{
    ProFx_ f;
    LnvNode abs = {0}, tbl = {0}, cell;
    ScanListModel_ lm;
    LnvTableCellDelegate cdel;
    LnvTableColumnDesc cols[3];
    LnvRect b;
    float at_end;
    uint32_t i;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &abs));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, abs));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 40u;
    for (i = 0u; i < 3u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = "Col";
        cols[i].width_dip = 200.0f;
    }
    cdel = lnv_table_cell_delegate_default();
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_LEFT, lnv_length(270.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_TOP, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length(240.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length(170.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tbl));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    /* Left to right: 240 wide less 8 for the bar shows [168, 400) when the second column ends at the right edge. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tbl, LNV_FOCUS_TAB));
    scan_push_key_(f.ui, LNV_KEY_RIGHT, 0u, 1100000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tbl).x - 168.0f) < 0.5f);

    /* Right to left. */
    scan_set_scroll_(f.ui, tbl, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_DIRECTION, (uint32_t)LNV_TEXT_DIRECTION_RTL));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 2000000LL);
    cell = scan_find_cell_(f.ui, tbl, "R0C1");
    LNV_REQUIRE(cell.id != 0u);
    b = lnv_node_window_bounds(f.ui, cell);
    LNV_CHECK(b.x + b.w <= 502.0f + 0.01f && b.x >= 302.0f - 0.01f);

    /* The thumb starts on the right; dragging it to the left edge shows the last column. */
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, 480.0f, 176.0f, 2100000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 440.0f, 176.0f, 2200000LL);
    LNV_CHECK(scan_get_scroll_(f.ui, tbl).x > 60.0f && scan_get_scroll_(f.ui, tbl).x < 200.0f);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, 200.0f, 176.0f, 2300000LL);
    scan_push_ptr_(f.ui, LNV_EVENT_POINTER_UP, 200.0f, 176.0f, 2400000LL);
    at_end = scan_get_scroll_(f.ui, tbl).x;
    LNV_CHECK(fabsf(at_end - 368.0f) < 0.5f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 2500000LL);

    /* The wheel to the right moves back towards the first column. */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true); /* and at once */
    scan_push_wheel_(f.ui, 380.0f, 100.0f, 1.0f, 0.0f, 2600000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tbl).x - (at_end - 48.0f)) < 0.5f);
    scan_push_wheel_(f.ui, 380.0f, 100.0f, -1.0f, 0.0f, 2700000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, tbl).x - at_end) < 0.5f);

    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static LnvUi *g_scan_reload_ui_;
static LnvNode g_scan_reload_pg_;

static LnvResult scan_pg_get_and_reload_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    if (g_scan_reload_ui_ != NULL) {
        LnvUi *ui = g_scan_reload_ui_;
        g_scan_reload_ui_ = NULL;
        LNV_CHECK_OK(lnv_property_grid_refresh(ui, g_scan_reload_pg_));
    }
    return scan_pg_get_(s, id, out);
}

static const LnvPropertySourceVtbl g_scan_pg_reload_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    scan_pg_count_, scan_pg_describe_, scan_pg_get_and_reload_, scan_pg_set_,
};

/* A source that reloads the grid while a screen reader asks for a row: the row is gone, and so is its name. */
static void test_scan_property_grid_reload_in_semantics(void)
{
    ProFx_ f;
    LnvNode pg = {0};
    ScanPropSource_ ps;
    LnvSemanticId kids[16];
    LnvSemanticInfo si;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_reload_vtbl_;
    ps.count = 3u;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg));
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &ps.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, pg));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);
    LNV_REQUIRE(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(pg), kids, 16u) >= 2u);

    g_scan_reload_ui_ = f.ui;
    g_scan_reload_pg_ = pg;
    si = lnv_semantic_info_init();
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, kids[1], &si), LNV_ERR_NOT_FOUND);
    LNV_CHECK(g_scan_reload_ui_ == NULL);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[1], &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "enabled") == 0);

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* #11, #5, #13, #14: scroll events & semantics, commit_sort(NONE), TreeItem CLICK/SCROLL_INTO_VIEW, TableView focus/hit. */
static void test_scan_tree_table_scroll_events_and_semantics(void)
{
    ProFx_ f;
    LnvNode abs = {0}, tv = {0}, tbl = {0}, btn = {0};
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    LnvTreeViewDelegate tdel;
    LnvTableCellDelegate cdel;
    LnvTableColumnDesc col;
    ScanScrollLog_ tv_log, tbl_log;
    LnvSemanticInfo si;
    LnvValue arg;
    uint64_t epoch = 0ull;
    bool committed = false;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &abs));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, abs));

    memset(&tv_log, 0, sizeof(tv_log));
    memset(&tbl_log, 0, sizeof(tbl_log));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_LEFT, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_TOP, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length(220.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length(140.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 30u;
    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = scan_create_text_item_;
    tdel.bind_item = scan_bind_tree_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &tv_log, NULL));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tv));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_LEFT, lnv_length(250.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_ABSOLUTE_TOP, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length(260.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length(170.0f, LNV_UNIT_DP)));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 30u;
    col = lnv_table_column_desc_default();
    col.column_id = 1u;
    col.title_utf8 = "Col";
    col.width_dip = 220.0f;
    col.sortable = true;
    cdel = lnv_table_cell_delegate_default();
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, &col, 1u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_node_on(f.ui, tbl, LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &tbl_log, NULL));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, tbl));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, btn, LNV_PROP_ABSOLUTE_LEFT, lnv_length(10.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, btn, LNV_PROP_ABSOLUTE_TOP, lnv_length(220.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, btn, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, btn, LNV_PROP_HEIGHT, lnv_length(32.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_append(f.ui, abs, btn));

    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    /* #11 TreeView: wheel + End emit SCROLL with non-NULL args; scroll_v_percent==100; SCROLL action works. */
    scan_push_wheel_(f.ui, 60.0f, 50.0f, 0.0f, -1.0f, 2000000LL);
    LNV_CHECK(tv_log.count == 1u && tv_log.null_args == 0u && tv_log.last_delta.y > 0.0f);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_TAB));
    scan_push_key_(f.ui, LNV_KEY_END, 0u, 3000000LL);
    LNV_CHECK(tv_log.count == 2u && tv_log.null_args == 0u && tv_log.last_delta.y > 0.0f);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tv), &si));
    LNV_CHECK(fabsf(si.scroll_v_percent - 100.0f) < 1.0f);
    LNV_CHECK((si.base.actions & LNV_SEM_ACTION_SCROLL) != 0u);
    memset(&arg, 0, sizeof(arg));
    arg.type = LNV_VALUE_POINT;
    arg.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(tv), LNV_SEM_ACTION_SCROLL, &arg));
    LNV_CHECK(scan_get_scroll_(f.ui, tv).y > 200.0f && scan_get_scroll_(f.ui, tv).y < 500.0f);

    /* #13 TreeItem: CLICK, FOCUSABLE, SCROLL_INTO_VIEW. */
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(tv, 1u), &si));
    LNV_CHECK((si.base.actions & LNV_SEM_ACTION_CLICK) != 0u);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_FOCUSABLE) != 0u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(tv, 1u), LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(tv, 1u), LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL));
    LNV_CHECK(scan_get_scroll_(f.ui, tv).y < 1.0f);

    /* #11 TableView: wheel + End emit SCROLL with non-NULL args; scroll_v_percent==100; SCROLL action works. */
    scan_push_wheel_(f.ui, 300.0f, 80.0f, 0.0f, -1.0f, 4000000LL);
    LNV_CHECK(tbl_log.count == 1u && tbl_log.null_args == 0u && tbl_log.last_delta.y > 0.0f);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tbl, LNV_FOCUS_TAB));
    scan_push_key_(f.ui, LNV_KEY_END, 0u, 5000000LL);
    LNV_CHECK(tbl_log.count == 2u && tbl_log.null_args == 0u && tbl_log.last_delta.y > 0.0f);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tbl), &si));
    LNV_CHECK(fabsf(si.scroll_v_percent - 100.0f) < 1.0f);
    LNV_CHECK((si.base.actions & LNV_SEM_ACTION_SCROLL) != 0u);

    /* #5 TableView: commit_sort(LNV_SORT_NONE) succeeds when epoch matches. */
    LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tbl, 1u, LNV_SORT_ASC, &epoch));
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tbl, epoch, 1u, LNV_SORT_ASC, &committed));
    LNV_CHECK(committed == true);
    LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tbl, 1u, LNV_SORT_NONE, &epoch));
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tbl, epoch, 1u, LNV_SORT_NONE, &committed));
    LNV_CHECK(committed == true);

    /* #14 TableView: row FOCUSED only when table has focus; semantic_hit_test returns 0 on header and 1 on row 0. */
    scan_set_scroll_(f.ui, tbl, 0.0f, 0.0f);
    pro_step_frame_(f.ui, 600.0f, 500.0f, 6000000LL);
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, 0u, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_TAB));
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(tbl, 1u), &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_FOCUSED) == 0u);
    {
        LnvSemanticId h_hdr = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(300.0f, 22.0f));
        LnvSemanticId h_row = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(480.0f, 50.0f));
        LNV_CHECK(h_hdr.node.id == tbl.id && h_hdr.sub_id == 0u);
        LNV_CHECK(h_row.node.id == tbl.id && h_row.sub_id == 1u);
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* #12, #17: PropertyGrid semantic virtual children, scroll semantics, and desc_h consistency. */
static void test_scan_property_grid_semantics_and_desc_h(void)
{
    ProFx_ f;
    LnvNode pg = {0}, col_box = {0};
    ScanPropSource_ ps;
    LnvSemanticId kids[16];
    uint32_t cnt;
    LnvSemanticInfo si;
    LnvSemanticId f0, f1;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_vtbl_;
    ps.count = 3u;
    ps.flag = false;
    ps.num = 7;
    (void)snprintf(ps.text, sizeof(ps.text), "hello");

    /* #17: unconstrained parent height with 5 rows (2 groups + 3 props). */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col_box));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, col_box));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pg, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, true));
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, &ps.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, col_box, pg));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    LNV_CHECK_OK(lnv_node_focus(f.ui, pg, LNV_FOCUS_TAB));
    scan_push_key_(f.ui, LNV_KEY_END, 0u, 2000000LL);
    LNV_CHECK(fabsf(scan_get_scroll_(f.ui, pg).y) < 0.01f);

    /* #12: virtual children = 2 groups + 3 properties = 5 rows. */
    cnt = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(pg), kids, 16u);
    LNV_CHECK(cnt == 5u);
    if (cnt >= 2u) {
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &si));
        LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "General") == 0);
        LNV_CHECK((si.base.actions & (LNV_SEM_ACTION_COLLAPSE | LNV_SEM_ACTION_EXPAND)) != 0u);

        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[1], &si));
        LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "enabled") == 0);
        LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, "false") == 0);
        LNV_CHECK((si.base.actions & LNV_SEM_ACTION_CLICK) != 0u);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, kids[1], LNV_SEM_ACTION_CLICK, NULL));
        LNV_CHECK(ps.flag == true);
    }

    scan_push_key_(f.ui, LNV_KEY_HOME, 0u, 3000000LL);
    f0 = lnv_ui_semantic_focused(f.ui);
    scan_push_key_(f.ui, LNV_KEY_DOWN, 0u, 4000000LL);
    f1 = lnv_ui_semantic_focused(f.ui);
    LNV_CHECK(f0.node.id == pg.id && f1.node.id == pg.id && f0.sub_id != f1.sub_id);

    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static bool scan_readback_rgba_(LnvGpuDevice *dev, LnvGpuTexture tex, uint32_t w, uint32_t h,
                                uint32_t pitch, unsigned char *out_rgba)
{
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvResult r;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_buffer_create(dev, &bd, NULL, &rb) != LNV_OK) return false;
    r = lnv_gpu_begin_frame(dev, NULL);
    if (r == LNV_OK) r = lnv_gpu_acquire_command_buffer(dev, &cmd);
    if (r == LNV_OK) {
        memset(&reg, 0, sizeof(reg));
        reg.width = w;
        reg.height = h;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, pitch);
        r = lnv_gpu_submit(dev, cmd);
    }
    if (r == LNV_OK) r = lnv_gpu_end_frame(dev);
    if (r == LNV_OK) r = lnv_gpu_wait_idle(dev);
    if (r == LNV_OK) r = lnv_gpu_buffer_read(dev, rb, 0u, out_rgba, (uint64_t)pitch * (uint64_t)h);
    lnv_gpu_buffer_destroy(dev, rb);
    return r == LNV_OK;
}

static LnvResult scan_create_red_panel_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out_node)
{
    LnvValue bg;
    LnvResult r;
    LNV_UNUSED(vt);
    LNV_UNUSED(user);
    r = lnv_node_create(ui, LNV_WIDGET_PANEL, out_node);
    if (r != LNV_OK) return r;
    memset(&bg, 0, sizeof(bg));
    bg.type = LNV_VALUE_BRUSH;
    bg.u.brush.kind = LNV_PAINT_SOLID;
    bg.u.brush.color = lnv_color8(230u, 20u, 20u, 255u);
    (void)lnv_node_set(ui, *out_node, LNV_PROP_BACKGROUND, &bg);
    return lnv_node_set_length(ui, *out_node, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)); /* nothing in it: it would be flat */
}

static LnvResult scan_create_red_cell_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out_node)
{
    return scan_create_red_panel_(ui, col_id, user, out_node);
}

static void scan_noop_bind_tree_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t nid,
                                 uint32_t depth, bool expanded, bool has_ch, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(item); LNV_UNUSED(m); LNV_UNUSED(nid);
    LNV_UNUSED(depth); LNV_UNUSED(expanded); LNV_UNUSED(has_ch); LNV_UNUSED(user);
}

static void scan_noop_bind_cell_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t col_id,
                                 void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(cell); LNV_UNUSED(m); LNV_UNUSED(row); LNV_UNUSED(col_id); LNV_UNUSED(user);
}

/* Red rows in a tree and a table that are scrolled: no red outside of the two, on the header or on the scrollbar. */
static void scan_render_red_rows_(LnvGpuDevice *dev, LnvRender2D *r2d)
{
    const uint32_t px_w = 600u, px_h = 380u;
    const uint32_t pitch = ((px_w * 4u) + 255u) & ~255u;
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0};
    LnvContext *ctx = lnv_gpu_device_context(dev);
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode abs = {0}, tv = {0}, tbl = {0}, pg = {0};
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    ScanPropSource_ ps;
    LnvTreeViewDelegate tdel;
    LnvTableCellDelegate cdel;
    LnvTableColumnDesc cols[3];
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    unsigned char *rgba = NULL;
    uint32_t i;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = px_w;
    td.height = px_h;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), abs));

    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 30u;
    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = scan_create_red_panel_;
    tdel.bind_item = scan_noop_bind_tree_;
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_ABSOLUTE_LEFT, lnv_length(20.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_ABSOLUTE_TOP, lnv_length(50.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length(220.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length(120.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_append(ui, abs, tv));

    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 30u;
    for (i = 0u; i < 3u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = (i == 0u) ? "Name" : ((i == 1u) ? "Type" : "Size");
        cols[i].width_dip = 160.0f;
    }
    cdel = lnv_table_cell_delegate_default();
    cdel.create_cell = scan_create_red_cell_;
    cdel.bind_cell = scan_noop_bind_cell_;
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(ui, tbl, LNV_PROP_ABSOLUTE_LEFT, lnv_length(260.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tbl, LNV_PROP_ABSOLUTE_TOP, lnv_length(50.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tbl, LNV_PROP_WIDTH, lnv_length(300.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tbl, LNV_PROP_HEIGHT, lnv_length(150.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tbl, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, tbl, LNV_PROP_HEADER_HEIGHT, 30.0f));
    LNV_CHECK_OK(lnv_node_set_bool(ui, tbl, LNV_PROP_SHOW_HEADER, true));
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, tbl, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tbl, &lm.base));
    LNV_CHECK_OK(lnv_node_append(ui, abs, tbl));

    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_vtbl_;
    ps.count = 3u;
    ps.flag = true;
    ps.num = 42;
    (void)snprintf(ps.text, sizeof(ps.text), "sample");
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pg));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_ABSOLUTE_LEFT, lnv_length(20.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_ABSOLUTE_TOP, lnv_length(215.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_WIDTH, lnv_length(540.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_HEIGHT, lnv_length(150.0f, LNV_UNIT_DP)));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, &ps.base));
    LNV_CHECK_OK(lnv_node_append(ui, abs, pg));

    scan_set_scroll_(ui, tv, 0.0f, 48.0f);
    scan_set_scroll_(ui, tbl, 0.0f, 20.0f);
    {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        fi.width = (float)px_w;
        fi.height = (float)px_h;
        fi.content_scale = 1.0f;
        fi.time_ns = 1000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
    }

    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.content_scale = 1.0f;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(255u, 0u, 255u, 255u);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    rgba = (unsigned char *)malloc((size_t)pitch * (size_t)px_h);
    LNV_REQUIRE(rgba != NULL);
    LNV_REQUIRE(scan_readback_rgba_(dev, tex, px_w, px_h, pitch, rgba));

    {
        uint32_t x, y;
        uint32_t leak_outside = 0u, leak_header = 0u, sb_non_red = 0u, red = 0u;
        for (y = 38u; y < 48u; ++y) {
            for (x = 24u; x < 236u; ++x) {
                const unsigned char *p = rgba + (size_t)y * pitch + (size_t)x * 4u;
                if (p[0] > 180u && p[1] < 80u && p[2] < 80u) leak_outside++;
            }
        }
        for (y = 172u; y < 182u; ++y) {
            for (x = 24u; x < 236u; ++x) {
                const unsigned char *p = rgba + (size_t)y * pitch + (size_t)x * 4u;
                if (p[0] > 180u && p[1] < 80u && p[2] < 80u) leak_outside++;
            }
        }
        for (y = 38u; y < 48u; ++y) {
            for (x = 264u; x < 556u; ++x) {
                const unsigned char *p = rgba + (size_t)y * pitch + (size_t)x * 4u;
                if (p[0] > 180u && p[1] < 80u && p[2] < 80u) leak_outside++;
            }
        }
        for (y = 202u; y < 212u; ++y) {
            for (x = 264u; x < 556u; ++x) {
                const unsigned char *p = rgba + (size_t)y * pitch + (size_t)x * 4u;
                if (p[0] > 180u && p[1] < 80u && p[2] < 80u) leak_outside++;
            }
        }
        for (y = 54u; y < 76u; ++y) {
            for (x = 264u; x < 556u; ++x) {
                const unsigned char *p = rgba + (size_t)y * pitch + (size_t)x * 4u;
                if (p[0] > 180u && p[1] < 80u && p[2] < 80u) leak_header++;
            }
        }
        for (y = 60u; y < 160u; ++y) {
            const unsigned char *p = rgba + (size_t)y * pitch + (size_t)235u * 4u;
            if (!(p[0] > 180u && p[1] < 80u && p[2] < 80u)) sb_non_red++;
        }
        for (y = 60u; y < 160u; ++y) {
            const unsigned char *p = rgba + (size_t)y * pitch;
            if (p[4u * 100u] > 180u && p[4u * 100u + 1u] < 80u) red++;
            if (p[4u * 400u] > 180u && p[4u * 400u + 1u] < 80u) red++;
        }
        LNV_CHECK(red > 100u); /* or the rest shows nothing */
        LNV_CHECK(leak_outside == 0u);
        LNV_CHECK(leak_header == 0u);
        LNV_CHECK(sb_non_red >= 90u);
    }

    free(rgba);
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tbl, NULL));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, NULL));
    lnv_ui_destroy(ui);
    lnv_gpu_texture_destroy(dev, tex);
}

static void test_scan_n1_n4_offscreen_pixels(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = LNV_GPU_BACKEND_AUTO;
    if (lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK) {
        printf("  SKIP: no GPU device on this machine\n");
    } else {
        scan_render_red_rows_(dev, r2d);
    }
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (dev != NULL) lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}

/* ==== Round 083: Branch 2 failing regression tests (58-rfc-vs-code.md) ======================= */

typedef struct TsScrollLog_ {
    uint32_t count;
    uint32_t null_args;
    LnvVec2 last_offset;
    LnvVec2 last_delta;
} TsScrollLog_;

static void ts_on_scroll_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TsScrollLog_ *log = (TsScrollLog_ *)user;
    LNV_UNUSED(ui);
    log->count++;
    if (ev->args == NULL) {
        log->null_args++;
    } else if (ev->type == LNV_UI_EVENT_SCROLL) { /* some tests count other events with it */
        const LnvScrollEventArgs *sa = (const LnvScrollEventArgs *)ev->args;
        log->last_offset = sa->offset;
        log->last_delta = sa->delta;
    }
}

typedef struct TsResizeLog_ {
    uint32_t count;
    uint32_t last_idx;
    float last_before;
    float last_after;
} TsResizeLog_;

static void ts_on_resize_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TsResizeLog_ *log = (TsResizeLog_ *)user;
    LNV_UNUSED(ui);
    log->count++;
    if (ev->args != NULL) {
        const LnvSplitResizeEventArgs *ra = (const LnvSplitResizeEventArgs *)ev->args;
        log->last_idx = ra->splitter_index;
        log->last_before = ra->before_size;
        log->last_after = ra->after_size;
    }
}

static void ts_push_wheel_(LnvUi *ui, float x, float y, float wy, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_y = wy;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    pro_step_frame_(ui, 600.0f, 500.0f, ts);
}

static void ts_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    ev.timestamp_ns = ts + 1000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    pro_step_frame_(ui, 600.0f, 500.0f, ts + 2000LL);
}

/* #1 & #4: TextArea SCROLL args + Ctrl+End event + no spurious scroll + name & SET_VALUE & scroll %. */
static void test_scan_ts_text_area_scroll_and_semantics(void)
{
    ProFx_ f;
    LnvNode ta = {0};
    char buf[4096];
    size_t pos = 0u;
    uint32_t i;
    TsScrollLog_ log;
    LnvSemanticInfo si;
    LnvValue val;
    char out_buf[128];
    size_t out_len = 0u;

    LNV_REQUIRE(pro_fx_init_(&f));
    for (i = 0u; i < 50u; ++i) {
        int n = snprintf(buf + pos, sizeof(buf) - pos, "Line %u text content\n", i);
        if (n > 0) pos += (size_t)n;
    }

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, ta, LNV_PROP_TEXT, "line1\nline2"));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(ta), &si));
    LNV_CHECK(si.base.name == NULL || strcmp(si.base.name, "line1\nline2") != 0);
    LNV_CHECK((si.base.actions & LNV_SEM_ACTION_SET_VALUE) != 0u);
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_STRING;
    val.u.str.ptr = "updated";
    val.u.str.len = 7u;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(ta), LNV_SEM_ACTION_SET_VALUE, &val));
    LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, out_buf, sizeof(out_buf), &out_len));
    LNV_CHECK(out_len == 7u && strcmp(out_buf, "updated") == 0);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_READ_ONLY, true));
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(ta), &si));
    LNV_CHECK((si.base.actions & LNV_SEM_ACTION_SET_VALUE) == 0u);
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(ta), LNV_SEM_ACTION_SET_VALUE, &val) != LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_READ_ONLY, false));

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_text_area_set_text(f.ui, ta, buf, pos));
    LNV_CHECK_OK(lnv_node_on(f.ui, ta, LNV_UI_EVENT_SCROLL, 0u, ts_on_scroll_, &log, NULL));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 2000000LL);

    ts_push_wheel_(f.ui, 40.0f, 40.0f, -1.0f, 3000000LL);
    LNV_CHECK(log.count == 1u && log.null_args == 0u && log.last_delta.y > 0.0f);

    LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, ta, 49u));
    {
        uint32_t c_after = log.count;
        LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, ta, 49u));
        LNV_CHECK(log.count == c_after);
    }

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(ta), &si));
    LNV_CHECK(si.scroll_v_percent >= 0.0f);

    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_TAB));
    ts_push_key_(f.ui, LNV_KEY_HOME, LNV_MOD_PRIMARY, 4000000LL);
    {
        uint32_t before = log.count;
        ts_push_key_(f.ui, LNV_KEY_END, LNV_MOD_PRIMARY, 5000000LL);
        LNV_CHECK(log.count > before && log.null_args == 0u && log.last_delta.y > 0.0f);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== Review of the scrolling widgets, 2026-12-23 ============================================= */

typedef struct SrFx_ {
    ProFx_ f;
    LnvNode abs;
    int64_t t;
} SrFx_;

static bool sr_open_(SrFx_ *s, bool with_text)
{
    memset(s, 0, sizeof(*s));
    s->t = 1000000LL;
    if (!pro_fx_init_host_text_(&s->f, NULL, with_text)) return false;
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(s->f.ui), true); /* the wheel moves at once */
    LNV_CHECK_OK(lnv_node_create(s->f.ui, LNV_WIDGET_ABSOLUTE, &s->abs));
    LNV_CHECK_OK(lnv_node_append(s->f.ui, s->f.root, s->abs));
    return true;
}

static void sr_close_(SrFx_ *s)
{
    pro_fx_destroy_(&s->f);
    LNV_CHECK(s->f.stats.live_allocs == 0);
}

static void sr_frame_(SrFx_ *s)
{
    s->t += 16000000LL;
    pro_step_frame_(s->f.ui, 600.0f, 1000.0f, s->t);
}

static LnvNode sr_add_(SrFx_ *s, LnvNode parent, uint32_t type, float x, float y, float w, float h)
{
    LnvNode n = {0};
    LNV_CHECK_OK(lnv_node_create(s->f.ui, type, &n));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_append(s->f.ui, parent, n));
    return n;
}

static void sr_wheel_(SrFx_ *s, float x, float y, float wx, float wy, float unit)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = s->t;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_x = wx;
    ev.u.pointer.wheel_y = wy;
    ev.u.pointer.wheel_unit_dip = unit;
    LNV_CHECK_OK(lnv_ui_push_event(s->f.ui, &ev));
}

static void sr_click_(SrFx_ *s, float x, float y, uint32_t clicks)
{
    LnvEvent ev;
    uint32_t i;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = s->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    for (i = 1u; i <= clicks; ++i) {
        ev.u.pointer.clicks = i;
        ev.type = LNV_EVENT_POINTER_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(s->f.ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        LNV_CHECK_OK(lnv_ui_push_event(s->f.ui, &ev));
    }
}

static void sr_destroy_on_scroll_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    lnv_node_destroy(ui, *(const LnvNode *)user);
}

/* A handler of onScroll takes the view away, or the one around it, while the wheel event is still being handled. */
static void test_sr_scroll_view_destroyed_by_its_handler(void)
{
    int which;
    for (which = 0; which < 2; ++which) {
        SrFx_ s;
        LnvNode outer, box = {0}, inner, content = {0}, victim;
        LNV_REQUIRE(sr_open_(&s, false));
        outer = sr_add_(&s, s.abs, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 400.0f, 300.0f);
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_ABSOLUTE, &box));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, box, LNV_PROP_HEIGHT, lnv_length_dp(1000.0f)));
        LNV_CHECK_OK(lnv_node_append(s.f.ui, outer, box));
        inner = sr_add_(&s, box, LNV_WIDGET_SCROLL_VIEW, 10.0f, 10.0f, 200.0f, 150.0f);
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_COLUMN, &content));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(600.0f)));
        LNV_CHECK_OK(lnv_node_append(s.f.ui, inner, content));
        victim = which == 0 ? inner : outer;
        LNV_CHECK_OK(lnv_node_on(s.f.ui, inner, LNV_UI_EVENT_SCROLL, 0u, sr_destroy_on_scroll_, &victim, NULL));
        sr_frame_(&s);
        sr_wheel_(&s, 50.0f, 50.0f, 0.0f, -1.0f, 0.0f);
        sr_frame_(&s);
        LNV_CHECK(!lnv_node_is_valid(s.f.ui, inner));
        LNV_CHECK(lnv_node_is_valid(s.f.ui, outer) == (which == 0));
        if (which == 0) LNV_CHECK(scan_get_scroll_(s.f.ui, outer).y == 0.0f); /* the event was used */
        sr_frame_(&s);
        sr_close_(&s);
    }
}

static LnvNode sr_text_area_(SrFx_ *s, uint32_t lines, bool wrap)
{
    static char buf[8192];
    LnvNode ta = sr_add_(s, s->abs, LNV_WIDGET_TEXT_AREA, 10.0f, 10.0f, 300.0f, 200.0f);
    size_t pos = 0u;
    uint32_t i;
    for (i = 0u; i < lines && pos + 32u < sizeof(buf); ++i) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "Line %u text\n", i);
    }
    LNV_CHECK_OK(lnv_node_set_bool(s->f.ui, ta, LNV_PROP_WORD_WRAP, wrap));
    LNV_CHECK_OK(lnv_text_area_set_text(s->f.ui, ta, buf, pos));
    return ta;
}

/* Wrapped text has nothing at its sides, so it does not move there. */
static void test_sr_wrapped_text_stays(void)
{
    SrFx_ s;
    ScanScrollLog_ log;
    LnvNode ta;
    LnvRect before, after;
    uint32_t total = 0u;
    int i;
    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(sr_open_(&s, true));
    ta = sr_text_area_(&s, 3u, true);
    LNV_CHECK_OK(lnv_node_on(s.f.ui, ta, LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &log, NULL));
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(s.f.ui, lnv_semantic_id_node(ta), 0u, 4u, &before, 1u, &total));
    LNV_REQUIRE(total >= 1u);
    for (i = 0; i < 20; ++i) sr_wheel_(&s, 50.0f, 50.0f, 1.0f, 0.0f, 0.0f);
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(s.f.ui, lnv_semantic_id_node(ta), 0u, 4u, &after, 1u, &total));
    LNV_CHECK_NEAR(after.x, before.x, 1e-3f);
    LNV_CHECK_EQ_INT((int)log.count, 0);
    sr_close_(&s);
}

/* Text that does not wrap can be moved to the end of its longest line, and up to its last line, but not away. */
static void test_sr_text_ends(void)
{
    SrFx_ s;
    LnvNode outer, box = {0}, ta;
    LnvRect r, b;
    uint32_t total = 0u;
    int i;
    static const char text[] = "A line that is a good deal longer than the box with the text in it is wide, so it is cut.\n2\n3";
    LNV_REQUIRE(sr_open_(&s, true));
    outer = sr_add_(&s, s.abs, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 400.0f, 300.0f);
    LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_ABSOLUTE, &box));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, box, LNV_PROP_HEIGHT, lnv_length_dp(1000.0f)));
    LNV_CHECK_OK(lnv_node_append(s.f.ui, outer, box));
    ta = sr_add_(&s, box, LNV_WIDGET_TEXT_AREA, 10.0f, 10.0f, 300.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, ta, LNV_PROP_WORD_WRAP, false));
    LNV_CHECK_OK(lnv_text_area_set_text(s.f.ui, ta, text, sizeof(text) - 1u));
    sr_frame_(&s);
    /* A line is laid out when it is drawn or asked for. */
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(s.f.ui, lnv_semantic_id_node(ta), 80u, 89u, &r, 1u, &total));
    for (i = 0; i < 40; ++i) sr_wheel_(&s, 50.0f, 50.0f, 1.0f, 0.0f, 48.0f);
    sr_frame_(&s);
    b = lnv_node_window_bounds(s.f.ui, ta);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(s.f.ui, lnv_semantic_id_node(ta), 80u, 89u, &r, 1u, &total));
    LNV_REQUIRE(total >= 1u);
    LNV_CHECK(r.x > b.x && r.x + r.w <= b.x + b.w && r.x + r.w > b.x + b.w - 30.0f);
    /* All three lines fit, so the view around the box scrolls. */
    sr_wheel_(&s, 50.0f, 50.0f, 0.0f, -1.0f, 48.0f);
    sr_frame_(&s);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, outer).y, 48.0f, 0.5f);
    sr_close_(&s);
}

/* "One screen at a time" is 90 % of the box, whatever the font; three lines are three lines. */
static void test_sr_text_page_per_notch(void)
{
    static const float sizes[3] = {14.0f, 20.0f, 32.0f};
    int i;
    for (i = 0; i < 3; ++i) {
        SrFx_ s;
        ScanScrollLog_ log;
        LnvNode ta;
        memset(&log, 0, sizeof(log));
        LNV_REQUIRE(sr_open_(&s, true));
        ta = sr_text_area_(&s, 300u, false);
        LNV_CHECK_OK(lnv_node_set_float(s.f.ui, ta, LNV_PROP_FONT_SIZE, sizes[i]));
        LNV_CHECK_OK(lnv_node_on(s.f.ui, ta, LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &log, NULL));
        sr_frame_(&s);
        sr_wheel_(&s, 50.0f, 50.0f, 0.0f, -1.0f, 1000.0f);
        sr_frame_(&s);
        LNV_CHECK_EQ_INT((int)log.count, 1);
        LNV_CHECK_NEAR(log.last_delta.y, 180.0f, 1.0f);
        sr_close_(&s);
    }
}

/* Rows go away while the end is in view: the last ones left are shown, and the wheel works from there. */
static void test_sr_fewer_rows_than_before(void)
{
    SrFx_ s;
    LnvNode tv, tbl, pg;
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    ScanPropSource_ ps;
    LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
    LnvTableCellDelegate cdel = lnv_table_cell_delegate_default();
    LnvTableColumnDesc col = lnv_table_column_desc_default();
    LnvRect b;
    LnvNode ch;
    uint32_t seen, rows = 0u;

    LNV_REQUIRE(sr_open_(&s, false));
    tv = sr_add_(&s, s.abs, LNV_WIDGET_TREE_VIEW, 0.0f, 0.0f, 150.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_float(s.f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 200u;
    tdel.create_item = scan_create_text_item_;
    tdel.bind_item = scan_bind_tree_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(s.f.ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, tv, &tm.base));

    tbl = sr_add_(&s, s.abs, LNV_WIDGET_TABLE_VIEW, 160.0f, 0.0f, 150.0f, 230.0f);
    LNV_CHECK_OK(lnv_node_set_float(s.f.ui, tbl, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(s.f.ui, tbl, LNV_PROP_HEADER_HEIGHT, 30.0f));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 200u;
    col.column_id = 1u;
    col.title_utf8 = "A";
    col.width_dip = 100.0f;
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;
    LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, tbl, &col, 1u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(s.f.ui, tbl, &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, tbl, &lm.base));

    pg = sr_add_(&s, s.abs, LNV_WIDGET_PROPERTY_GRID, 320.0f, 0.0f, 250.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_CHECK_OK(lnv_node_set_float(s.f.ui, pg, LNV_PROP_ROW_HEIGHT, 28.0f));
    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_vtbl_;
    ps.count = 60u;
    LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, pg, &ps.base));
    sr_frame_(&s);
    scan_set_scroll_(s.f.ui, tv, 0.0f, 200.0f * 28.0f - 200.0f);
    scan_set_scroll_(s.f.ui, tbl, 0.0f, 200.0f * 28.0f - 200.0f);
    LNV_CHECK_OK(lnv_property_grid_visible_count(s.f.ui, pg, &rows));
    scan_set_scroll_(s.f.ui, pg, 0.0f, (float)rows * 28.0f - 200.0f);
    sr_frame_(&s);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tv).y, 5400.0f, 0.5f);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tbl).y, 5400.0f, 0.5f);

    /* 10 rows are 280 high: 80 can be scrolled. */
    tm.root_count = 10u;
    LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, tv, &tm.base));
    scan_set_scroll_(s.f.ui, tv, 0.0f, 5400.0f);
    lm.count = 10u;
    LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, tbl, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, tbl, &lm.base));
    scan_set_scroll_(s.f.ui, tbl, 0.0f, 5400.0f);
    LNV_CHECK_OK(lnv_property_grid_toggle_group(s.f.ui, pg, "Appearance"));
    sr_frame_(&s);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tv).y, 80.0f, 0.5f);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tbl).y, 80.0f, 0.5f);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, pg).y, 0.0f, 0.5f); /* four rows: all of them fit */

    b = lnv_node_window_bounds(s.f.ui, tv);
    for (seen = 0u, ch = lnv_node_first_child(s.f.ui, tv); ch.id != 0u; ch = lnv_node_next_sibling(s.f.ui, ch)) {
        LnvRect r = lnv_node_window_bounds(s.f.ui, ch);
        if (r.h > 0.0f && r.y < b.y + b.h && r.y + r.h > b.y) seen++;
    }
    LNV_CHECK(seen >= 7u);
    sr_wheel_(&s, 50.0f, 50.0f, 0.0f, 1.0f, 48.0f);
    sr_wheel_(&s, 200.0f, 100.0f, 0.0f, 1.0f, 48.0f);
    sr_frame_(&s);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tv).y, 32.0f, 0.5f);
    LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tbl).y, 32.0f, 0.5f);

    { /* Padding takes away from what is visible: 280 - (230 - 30 - 20). */
        LnvValue pad;
        memset(&pad, 0, sizeof(pad));
        pad.type = LNV_VALUE_THICKNESS;
        pad.u.thickness = lnv_thickness(10.0f, 10.0f, 10.0f, 10.0f);
        LNV_CHECK_OK(lnv_node_set(s.f.ui, tbl, LNV_PROP_PADDING, &pad));
        sr_frame_(&s);
        sr_wheel_(&s, 200.0f, 100.0f, 0.0f, -9.0f, 48.0f);
        sr_frame_(&s);
        LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, tbl).y, 100.0f, 0.5f);
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, tv, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, tbl, NULL));
    LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, pg, NULL));
    sr_close_(&s);
}

/* A notch over a new tree or table while memory runs out after `step` allocations. True if the view has moved. */
static bool sr_notch_without_memory_(bool table, int64_t step)
{
    SrFx_ s;
    LnvNode view;
    LnvEvent ev;
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
    LnvTableCellDelegate cdel = lnv_table_cell_delegate_default();
    LnvTableColumnDesc col = lnv_table_column_desc_default();
    ScanScrollLog_ log;
    float y;

    if (!sr_open_(&s, false)) return false;
    memset(&log, 0, sizeof(log));
    view = sr_add_(&s, s.abs, table ? LNV_WIDGET_TABLE_VIEW : LNV_WIDGET_TREE_VIEW, 0.0f, 0.0f, 150.0f, 200.0f);
    if (table) {
        lm.base.vtbl = &g_scan_list_vtbl_;
        lm.count = 200u;
        col.column_id = 1u;
        col.title_utf8 = "A";
        col.width_dip = 100.0f;
        cdel.create_cell = scan_create_tbl_cell_;
        cdel.bind_cell = scan_bind_tbl_cell_;
        LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, view, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(s.f.ui, view, &cdel));
        LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, view, &lm.base));
    } else {
        tm.base.vtbl = &g_scan_tree_vtbl_;
        tm.root_count = 200u;
        tdel.create_item = scan_create_text_item_;
        tdel.bind_item = scan_bind_tree_item_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(s.f.ui, view, &tdel));
        LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, view, &tm.base));
    }
    LNV_CHECK_OK(lnv_node_on(s.f.ui, view, LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &log, NULL));
    sr_frame_(&s);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = s.t;
    ev.u.pointer.x = 50.0f;
    ev.u.pointer.y = 100.0f;
    ev.u.pointer.wheel_y = -1.0f;
    ev.u.pointer.wheel_unit_dip = 48.0f;
    LNV_CHECK_OK(lnv_ui_push_event(s.f.ui, &ev));
    s.f.stats.fail_after = step;
    (void)lnv_ui_update(s.f.ui);
    s.f.stats.fail_after = -1;
    y = scan_get_scroll_(s.f.ui, view).y;
    if (y == 0.0f) {
        LNV_CHECK_EQ_INT(log.count, 0); /* no handler hears of a move that did not happen */
    } else {
        LNV_CHECK_NEAR(y, 48.0f, 0.5f);
    }
    if (table) {
        LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, view, NULL));
    } else {
        LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, view, NULL));
    }
    sr_close_(&s);
    return y != 0.0f;
}

static void test_sr_no_memory_no_event(void)
{
    uint32_t k;
    for (k = 0u; k < 2u; k++) {
        uint32_t moved = 0u;
        int64_t step;
        for (step = 0; step < 24; step++) moved += sr_notch_without_memory_(k != 0u, step) ? 1u : 0u;
        LNV_CHECK(moved > 0u && moved < 24u);
    }
}

/* Every widget that scrolls glides and ends exactly where a jump would have ended; each step is reported once. */
static void test_sr_every_widget_glides(void)
{
    SrFx_ s;
    LnvNode w[5];
    ScanScrollLog_ log[5];
    LnvVec2 sum[5];
    ScanTreeModel_ tm;
    ScanListModel_ lm;
    ScanPropSource_ ps;
    LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
    LnvTableCellDelegate cdel = lnv_table_cell_delegate_default();
    LnvListViewDelegate ldel = lnv_list_view_delegate_default();
    LnvTableColumnDesc cols[3];
    float line = 0.0f;
    uint32_t steps[5] = {0u, 0u, 0u, 0u, 0u};
    int i, k;

    LNV_REQUIRE(sr_open_(&s, true));
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(s.f.ui), false);
    w[0] = sr_text_area_(&s, 300u, false); /* at 10, 10 with 300 x 200 */
    w[1] = sr_add_(&s, s.abs, LNV_WIDGET_TREE_VIEW, 0.0f, 250.0f, 150.0f, 200.0f);
    w[2] = sr_add_(&s, s.abs, LNV_WIDGET_TABLE_VIEW, 200.0f, 250.0f, 150.0f, 200.0f);
    w[3] = sr_add_(&s, s.abs, LNV_WIDGET_PROPERTY_GRID, 0.0f, 500.0f, 250.0f, 200.0f);
    w[4] = sr_add_(&s, s.abs, LNV_WIDGET_LIST_VIEW, 300.0f, 500.0f, 250.0f, 200.0f);
    tm.base.vtbl = &g_scan_tree_vtbl_;
    tm.root_count = 200u;
    tdel.create_item = scan_create_text_item_;
    tdel.bind_item = scan_bind_tree_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(s.f.ui, w[1], &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, w[1], &tm.base));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 200u;
    for (i = 0; i < 3; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = (uint32_t)i + 1u;
        cols[i].title_utf8 = "A";
        cols[i].width_dip = 200.0f;
    }
    cdel.create_cell = scan_create_tbl_cell_;
    cdel.bind_cell = scan_bind_tbl_cell_;
    LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, w[2], cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(s.f.ui, w[2], &cdel));
    LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, w[2], &lm.base));
    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_vtbl_;
    ps.count = 60u;
    LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, w[3], &ps.base));
    ldel.create_item = scan_create_text_item_;
    ldel.bind_item = scan_bind_list_item_;
    LNV_CHECK_OK(lnv_node_set_float(s.f.ui, w[4], LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(s.f.ui, w[4], &ldel));
    LNV_CHECK_OK(lnv_list_view_set_model(s.f.ui, w[4], &lm.base));
    memset(log, 0, sizeof(log));
    memset(sum, 0, sizeof(sum));
    for (i = 0; i < 5; ++i) {
        if (i != 3) LNV_CHECK_OK(lnv_node_on(s.f.ui, w[i], LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &log[i], NULL));
    }
    sr_frame_(&s);

    sr_wheel_(&s, 50.0f, 50.0f, 0.0f, -1.0f, 48.0f);
    sr_wheel_(&s, 50.0f, 300.0f, 0.0f, -1.0f, 48.0f);
    sr_wheel_(&s, 250.0f, 350.0f, 1.0f, -1.0f, 48.0f);
    sr_wheel_(&s, 50.0f, 600.0f, 0.0f, -1.0f, 48.0f);
    sr_wheel_(&s, 350.0f, 600.0f, 0.0f, -1.0f, 48.0f);
    for (k = 0; k < 40; ++k) {
        int64_t deadline;
        sr_frame_(&s);
        for (i = 0; i < 5; ++i) {
            if (i == 3) { /* PropertyGrid has no onScroll */
                LnvVec2 at = scan_get_scroll_(s.f.ui, w[i]);
                log[i].count = at.y != sum[i].y ? 1u : 0u;
                log[i].last_delta = lnv_vec2(at.x - sum[i].x, at.y - sum[i].y);
                log[i].last_offset = at;
            }
            LNV_CHECK(log[i].count <= 1u && log[i].null_args == 0u);
            if (log[i].count == 0u) continue;
            LNV_CHECK(log[i].last_delta.y >= 0.0f && log[i].last_delta.y < 40.0f);
            sum[i].x += log[i].last_delta.x;
            sum[i].y += log[i].last_delta.y;
            LNV_CHECK_NEAR(log[i].last_offset.y, sum[i].y, 1e-2f);
            steps[i]++;
            log[i].count = 0u;
        }
        if (!lnv_ui_needs_frame(s.f.ui, &deadline)) break;
    }
    LNV_CHECK(k < 40);
    { /* three lines of text, whatever their height is; two areas tell, one of which is a line higher */
        float h[2];
        for (i = 0; i < 2; ++i) {
            LnvNode ta = {0};
            LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_TEXT_AREA, &ta));
            LNV_CHECK_OK(lnv_node_set_int(s.f.ui, ta, LNV_PROP_MIN_LINES, 4 + i));
            LNV_CHECK_OK(lnv_node_append(s.f.ui, s.abs, ta));
            sr_frame_(&s);
            h[i] = lnv_node_window_bounds(s.f.ui, ta).h;
        }
        line = h[1] - h[0];
        LNV_CHECK(line > 14.0f && fabsf(line - 16.0f) > 0.5f); /* 48 DIP are three lines of 16 */
        LNV_CHECK_NEAR(sum[0].y, 3.0f * line, 0.6f);
    }
    for (i = 0; i < 5; ++i) {
        LNV_CHECK(steps[i] >= 5u);
        if (i > 0) LNV_CHECK_NEAR(sum[i].y, 48.0f, 1e-2f);
        LNV_CHECK_NEAR(sum[i].x, i == 2 ? 48.0f : 0.0f, 1e-2f);
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, w[1], NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, w[2], NULL));
    LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, w[3], NULL));
    LNV_CHECK_OK(lnv_list_view_set_model(s.f.ui, w[4], NULL));
    sr_close_(&s);
}

/* What has come to its end leaves the wheel to the view around it. */
static void test_sr_ends_pass_the_wheel_on(void)
{
    int which;
    for (which = 0; which < 2; ++which) {
        SrFx_ s;
        ScanPropSource_ ps;
        LnvNode outer, box = {0}, inner;
        int i;
        LNV_REQUIRE(sr_open_(&s, false));
        LNV_CHECK_OK(lnv_ui_register_widget_menu(s.f.ui));
        LNV_CHECK_OK(lnv_ui_register_widget_menu_item(s.f.ui));
        outer = sr_add_(&s, s.abs, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 400.0f, 300.0f);
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_ABSOLUTE, &box));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, box, LNV_PROP_HEIGHT, lnv_length_dp(1000.0f)));
        LNV_CHECK_OK(lnv_node_append(s.f.ui, outer, box));
        inner = sr_add_(&s, box, which == 0 ? LNV_WIDGET_PROPERTY_GRID : LNV_WIDGET_MENU, 0.0f, 0.0f, 250.0f, 200.0f);
        memset(&ps, 0, sizeof(ps));
        if (which == 0) {
            ps.base.vtbl = &g_scan_pg_vtbl_;
            ps.count = 60u;
            LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, inner, &ps.base));
        } else {
            for (i = 0; i < 30; ++i) {
                LnvNode item = {0};
                LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_MENU_ITEM, &item));
                LNV_CHECK_OK(lnv_node_append(s.f.ui, inner, item));
            }
        }
        sr_frame_(&s);
        sr_wheel_(&s, 100.0f, 100.0f, 0.0f, 1.0f, 48.0f); /* at the start: nothing to do for both */
        sr_frame_(&s);
        sr_wheel_(&s, 100.0f, 100.0f, 0.0f, -1.0f, 48.0f);
        sr_frame_(&s);
        LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, outer).y, 0.0f, 0.0f);
        for (i = 0; i < 60; ++i) {
            sr_wheel_(&s, 100.0f, 100.0f, 0.0f, -1.0f, 48.0f);
            sr_frame_(&s);
            if (scan_get_scroll_(s.f.ui, outer).y > 0.0f) break;
        }
        LNV_CHECK(i > 5 && i < 60);
        LNV_CHECK_NEAR(scan_get_scroll_(s.f.ui, outer).y, 48.0f, 0.01f);
        if (which == 0) LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, inner, NULL));
        sr_close_(&s);
    }
}

/* Wheel down goes on to later tabs, as arrows and swiping do. */
static void test_sr_tab_bar_wheel(void)
{
    SrFx_ s;
    LnvNode tab;
    LnvValue v;
    int i;
    LNV_REQUIRE(sr_open_(&s, true));
    LNV_CHECK_OK(lnv_ui_register_widget_tab_view(s.f.ui));
    tab = sr_add_(&s, s.abs, LNV_WIDGET_TAB_VIEW, 0.0f, 0.0f, 300.0f, 200.0f);
    for (i = 0; i < 12; ++i) {
        LnvNode page = {0};
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_PANEL, &page));
        LNV_CHECK_OK(lnv_node_set_string(s.f.ui, page, LNV_PROP_TAB_VIEW_TITLE, "A rather long title"));
        LNV_CHECK_OK(lnv_node_append(s.f.ui, tab, page));
    }
    sr_frame_(&s);
    for (i = 0; i < 4; ++i) sr_wheel_(&s, 150.0f, 12.0f, 0.0f, -2.0f, 48.0f);
    sr_wheel_(&s, 150.0f, 12.0f, 0.0f, NAN, 48.0f); /* no number, no movement */
    sr_wheel_(&s, 150.0f, 12.0f, INFINITY, 0.0f, 48.0f);
    sr_frame_(&s);
    sr_click_(&s, 150.0f, 12.0f, 1u);
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_node_get(s.f.ui, tab, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK(v.u.i >= 2);
    for (i = 0; i < 4; ++i) sr_wheel_(&s, 150.0f, 12.0f, 0.0f, 2.0f, 48.0f);
    sr_frame_(&s);
    sr_click_(&s, 40.0f, 12.0f, 1u);
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_node_get(s.f.ui, tab, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK(v.u.i <= 1);
    sr_close_(&s);
}

/* Rows and columns end beside the bar, and setting the position that a table has raises no event. */
static void test_sr_rows_beside_the_bar(void)
{
    uint32_t rtl;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        SrFx_ s;
        LnvNode tree, table, c;
        ScanTreeModel_ tm;
        ScanListModel_ lm;
        ScanScrollLog_ log;
        LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
        LnvTableCellDelegate cdel = lnv_table_cell_delegate_default();
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        LnvRect b;
        float left = 1.0e6f, right = 0.0f;
        LNV_REQUIRE(sr_open_(&s, false));
        if (rtl != 0u) LNV_CHECK_OK(lnv_node_set_enum(s.f.ui, s.f.root, LNV_PROP_DIRECTION, 2u));
        tree = sr_add_(&s, s.abs, LNV_WIDGET_TREE_VIEW, 0.0f, 0.0f, 200.0f, 150.0f);
        table = sr_add_(&s, s.abs, LNV_WIDGET_TABLE_VIEW, 250.0f, 0.0f, 200.0f, 150.0f);
        tm.base.vtbl = &g_scan_tree_vtbl_;
        tm.root_count = 50u;
        tdel.create_item = scan_create_text_item_;
        tdel.bind_item = scan_bind_tree_item_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(s.f.ui, tree, &tdel));
        LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, tree, &tm.base));
        lm.base.vtbl = &g_scan_list_vtbl_;
        lm.count = 50u;
        col.column_id = 1u;
        col.title_utf8 = "A";
        col.width_dip = 100.0f;
        cdel.create_cell = scan_create_tbl_cell_;
        cdel.bind_cell = scan_bind_tbl_cell_;
        LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, table, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(s.f.ui, table, &cdel));
        LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, table, &lm.base));
        memset(&log, 0, sizeof(log));
        LNV_CHECK_OK(lnv_node_on(s.f.ui, table, LNV_UI_EVENT_SCROLL, 0u, scan_on_scroll_, &log, NULL));
        sr_frame_(&s);

        b = lnv_node_window_bounds(s.f.ui, tree);
        for (c = lnv_node_first_child(s.f.ui, tree); c.id != 0u; c = lnv_node_next_sibling(s.f.ui, c)) {
            LnvRect r = lnv_node_window_bounds(s.f.ui, c);
            if (!(r.w > 0.0f)) continue;
            left = fminf(left, r.x - b.x);
            right = fmaxf(right, r.x + r.w - b.x);
        }
        LNV_CHECK(left >= 0.0f && right > 150.0f && right <= 192.0f);
        right = 0.0f;
        b = lnv_node_window_bounds(s.f.ui, table);
        for (c = lnv_node_first_child(s.f.ui, table); c.id != 0u; c = lnv_node_next_sibling(s.f.ui, c)) {
            LnvRect r = lnv_node_window_bounds(s.f.ui, c);
            if (r.w > 0.0f) right = fmaxf(right, r.x + r.w - b.x);
        }
        LNV_CHECK(right > 80.0f && right <= 184.0f); /* 200 less the bar and what a cell keeps free */

        LNV_CHECK_OK(lnv_node_focus(s.f.ui, table, LNV_FOCUS_TAB));
        scan_push_key_(s.f.ui, LNV_KEY_DOWN, 0u, s.t);
        scan_push_key_(s.f.ui, LNV_KEY_DOWN, 0u, s.t);
        sr_frame_(&s);
        LNV_CHECK_EQ_U64(log.count, 0u); /* the rows were in view already */
        sr_wheel_(&s, 300.0f, 100.0f, 0.0f, -1.0f, 48.0f);
        sr_frame_(&s);
        LNV_CHECK_EQ_U64(log.count, 1u);
        sr_wheel_(&s, 300.0f, 100.0f, 1.0f, 0.0f, 48.0f); /* nothing to go to at the side */
        sr_frame_(&s);
        LNV_CHECK_EQ_U64(log.count, 1u);
        LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, tree, NULL));
        LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, table, NULL));
        sr_close_(&s);
    }
}

static LnvResult sr_create_check_box_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out_node)
{
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, out_node);
}

static void sr_bind_nothing_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t col_id, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cell);
    LNV_UNUSED(m);
    LNV_UNUSED(row);
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
}

/* What is pressed on a scrollbar is the scrollbar, whatever cell is below it. */
static void test_sr_table_bars_are_not_cells(void)
{
    int header;
    for (header = 0; header < 2; ++header) {
        SrFx_ s;
        ScanListModel_ lm;
        LnvNode tbl;
        LnvTableCellDelegate del = lnv_table_cell_delegate_default();
        LnvTableColumnDesc cols[4];
        float x, y;
        int i;
        LNV_REQUIRE(sr_open_(&s, false));
        tbl = sr_add_(&s, s.abs, LNV_WIDGET_TABLE_VIEW, 0.0f, 0.0f, 300.0f, 200.0f);
        LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, tbl, LNV_PROP_SHOW_HEADER, header != 0));
        for (i = 0; i < 4; ++i) {
            cols[i] = lnv_table_column_desc_default();
            cols[i].column_id = (uint32_t)i + 1u;
            cols[i].title_utf8 = "A";
            cols[i].width_dip = 140.0f;
        }
        lm.base.vtbl = &g_scan_list_vtbl_;
        lm.count = 100u;
        del.create_cell = sr_create_check_box_;
        del.bind_cell = sr_bind_nothing_;
        LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, tbl, cols, 4u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(s.f.ui, tbl, &del));
        LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, tbl, &lm.base));
        sr_frame_(&s);
        for (x = 5.0f; x < 295.0f; x += 5.0f) {
            LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(s.f.ui, lnv_vec2(x, 193.0f)), tbl));
            LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(s.f.ui, lnv_vec2(x, 198.0f)), tbl));
        }
        for (y = 40.0f; y < 195.0f; y += 5.0f) {
            LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(s.f.ui, lnv_vec2(296.0f, y)), tbl));
        }
        LNV_CHECK(!lnv_node_eq(lnv_ui_hit_test(s.f.ui, lnv_vec2(20.0f, 100.0f)), tbl));
        LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, tbl, NULL));
        sr_close_(&s);
    }
}

/* Parts of notches add up without loss, and a fast turn makes as many steps as it has notches. */
static void test_sr_spin_box_counts_every_notch(void)
{
    SrFx_ s;
    LnvNode sb, other;
    double v = 0.0;
    int i;
    LNV_REQUIRE(sr_open_(&s, false));
    sb = sr_add_(&s, s.abs, LNV_WIDGET_SPIN_BOX, 0.0f, 0.0f, 120.0f, 30.0f);
    other = sr_add_(&s, s.abs, LNV_WIDGET_BUTTON, 0.0f, 100.0f, 120.0f, 30.0f);
    LNV_CHECK_OK(lnv_spin_box_set_range(s.f.ui, sb, 0.0, 1000.0, 1.0, 0));
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_node_focus(s.f.ui, sb, LNV_FOCUS_POINTER));
    for (i = 0; i < 10; ++i) sr_wheel_(&s, 20.0f, 10.0f, 0.0f, 0.9f, 48.0f);
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_spin_box_get_value(s.f.ui, sb, &v));
    LNV_CHECK_NEAR(v, 9.0, 1e-9);
    sr_wheel_(&s, 20.0f, 10.0f, 0.0f, 3.0f, 48.0f);
    sr_wheel_(&s, 20.0f, 10.0f, 0.0f, 0.9f, 48.0f);
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_spin_box_get_value(s.f.ui, sb, &v));
    LNV_CHECK_NEAR(v, 12.0, 1e-9);
    /* What was left does not wait for the next visit. */
    LNV_CHECK_OK(lnv_node_focus(s.f.ui, other, LNV_FOCUS_POINTER));
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_node_focus(s.f.ui, sb, LNV_FOCUS_POINTER));
    sr_wheel_(&s, 20.0f, 10.0f, 0.0f, 0.2f, 48.0f);
    sr_frame_(&s);
    LNV_CHECK_OK(lnv_spin_box_get_value(s.f.ui, sb, &v));
    LNV_CHECK_NEAR(v, 12.0, 1e-9);
    sr_close_(&s);
}

typedef struct SrSplit_ {
    LnvNode label;
    LnvNode victim;
    LnvResult set;
    float before;
    uint32_t count;
} SrSplit_;

static void sr_on_resize_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    SrSplit_ *c = (SrSplit_ *)user;
    c->count++;
    c->before = ((const LnvSplitResizeEventArgs *)ev->args)->before_size;
    c->set = lnv_node_set_string(ui, c->label, LNV_PROP_TEXT, "resized");
    lnv_node_destroy(ui, c->victim);
}

/* The event of a double click comes when the sizes are known, and handlers may do what they always may. */
static void test_sr_split_double_click_handler(void)
{
    int which;
    for (which = 0; which < 2; ++which) {
        SrFx_ s;
        SrSplit_ c;
        LnvNode sv, p0 = {0}, p1 = {0};
        const char *text;
        memset(&c, 0, sizeof(c));
        LNV_REQUIRE(sr_open_(&s, false));
        LNV_CHECK_OK(lnv_ui_register_widget_split_view(s.f.ui));
        c.label = sr_add_(&s, s.abs, LNV_WIDGET_TEXT, 0.0f, 300.0f, 100.0f, 20.0f);
        sv = sr_add_(&s, s.abs, LNV_WIDGET_SPLIT_VIEW, 0.0f, 0.0f, 408.0f, 200.0f);
        c.victim = which == 0 ? sr_add_(&s, s.abs, LNV_WIDGET_PANEL, 0.0f, 340.0f, 100.0f, 20.0f) : sv;
        LNV_CHECK_OK(lnv_node_set_float(s.f.ui, sv, LNV_PROP_SPLITTER_THICKNESS, 8.0f));
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_PANEL, &p0));
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_PANEL, &p1));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, p0, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_append(s.f.ui, sv, p0));
        LNV_CHECK_OK(lnv_node_append(s.f.ui, sv, p1));
        LNV_CHECK_OK(lnv_node_on(s.f.ui, sv, LNV_UI_EVENT_RESIZE, 0u, sr_on_resize_, &c, NULL));
        sr_frame_(&s);
        LNV_CHECK_NEAR(lnv_node_window_bounds(s.f.ui, p0).w, 100.0f, 0.5f);
        sr_click_(&s, 104.0f, 50.0f, 2u);
        sr_frame_(&s);
        LNV_CHECK_EQ_INT((int)c.count, 1);
        LNV_CHECK_OK(c.set);
        LNV_CHECK_NEAR(c.before, 200.0f, 0.5f);
        text = lnv_node_get_string(s.f.ui, c.label, LNV_PROP_TEXT, NULL);
        LNV_CHECK(text != NULL && strcmp(text, "resized") == 0);
        LNV_CHECK(!lnv_node_is_valid(s.f.ui, c.victim));
        sr_frame_(&s);
        LNV_CHECK_EQ_INT((int)c.count, 1);
        if (which == 0) { /* once more: the panes are of the same size already */
            sr_click_(&s, 204.0f, 50.0f, 2u);
            sr_frame_(&s);
            LNV_CHECK_OK(lnv_node_set_length(s.f.ui, sv, LNV_PROP_WIDTH, lnv_length_dp(500.0f)));
            sr_frame_(&s);
            LNV_CHECK_EQ_INT((int)c.count, 1);
        }
        sr_close_(&s);
    }
}

/* An open editor scrolls with its row. Where the row is cut off by the grid's edge, so is the editor. */
static void test_sr_editor_stays_in_the_grid(void)
{
    SrFx_ s;
    LnvNode above, pg, ed, hit;
    ScanPropSource_ ps;
    LnvRect b;
    LNV_REQUIRE(sr_open_(&s, false));
    pg = sr_add_(&s, s.abs, LNV_WIDGET_PROPERTY_GRID, 10.0f, 50.0f, 300.0f, 220.0f);
    LNV_CHECK_OK(lnv_node_set_float(s.f.ui, pg, LNV_PROP_ROW_HEIGHT, 28.0f));
    above = sr_add_(&s, s.abs, LNV_WIDGET_BUTTON, 10.0f, 10.0f, 300.0f, 40.0f);
    LNV_CHECK_OK(lnv_node_set_int(s.f.ui, pg, LNV_PROP_Z_INDEX, 1)); /* what sticks out would be on top */
    memset(&ps, 0, sizeof(ps));
    ps.base.vtbl = &g_scan_pg_vtbl_;
    ps.count = 60u;
    LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, pg, &ps.base));
    sr_frame_(&s);
    /* The rows are: a group, enabled, count. The third one has a SpinBox. */
    sr_click_(&s, 250.0f, 50.0f + 2.5f * 28.0f, 2u);
    sr_frame_(&s);
    LNV_REQUIRE(lnv_wpg_active_editor_for_test_(s.f.ui, pg, NULL, NULL));
    ed = lnv_node_first_child(s.f.ui, pg);
    scan_set_scroll_(s.f.ui, pg, 0.0f, 2.0f * 28.0f + 14.0f);
    sr_frame_(&s);
    b = lnv_node_window_bounds(s.f.ui, ed);
    LNV_CHECK(b.y < 45.0f && b.y + b.h > 52.0f); /* half of it is above the grid */
    hit = lnv_ui_hit_test(s.f.ui, lnv_vec2(250.0f, 47.0f));
    LNV_CHECK(lnv_node_eq(hit, above));
    hit = lnv_ui_hit_test(s.f.ui, lnv_vec2(250.0f, 53.0f));
    LNV_CHECK(hit.id == ed.id || lnv_uiev_is_ancestor_ext_(s.f.ui, ed, hit));
    LNV_CHECK_OK(lnv_property_grid_set_source(s.f.ui, pg, NULL));
    sr_close_(&s);
}

/* #9 & #10: SplitView collapse keeps splitter inside bounds; double-click emits RESIZE on next layout. */
static void test_scan_ts_split_view_collapse_and_dblclick(void)
{
    ProFx_ f;
    LnvNode sv = {0}, p0 = {0}, p1 = {0};
    TsResizeLog_ rlog;
    LnvRect b0, b1, svb;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_CHECK_OK(lnv_ui_register_widget_split_view(f.ui));

    memset(&rlog, 0, sizeof(rlog));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SPLIT_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, sv, LNV_PROP_SPLITTER_THICKNESS, 8.0f));
    LNV_CHECK_OK(lnv_node_on(f.ui, sv, LNV_UI_EVENT_RESIZE, 0u, ts_on_resize_, &rlog, NULL));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sv));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p0));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSIBLE, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, sv, p0));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p1, LNV_PROP_SPLIT_VIEW_COLLAPSIBLE, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, sv, p1));

    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSED, true));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 2000000LL);
    svb = lnv_node_window_bounds(f.ui, sv);
    b1 = lnv_node_window_bounds(f.ui, p1);
    LNV_CHECK(b1.x >= svb.x + 7.5f && b1.x + b1.w <= svb.x + svb.w + 0.5f);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSED, false));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p1, LNV_PROP_SPLIT_VIEW_COLLAPSED, true));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 3000000LL);
    b0 = lnv_node_window_bounds(f.ui, p0);
    LNV_CHECK(b0.x + b0.w <= svb.x + svb.w - 7.5f);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p1, LNV_PROP_SPLIT_VIEW_COLLAPSED, false));
    pro_step_frame_(f.ui, 600.0f, 500.0f, 4000000LL);
    {
        LnvEvent ev;
        b0 = lnv_node_window_bounds(f.ui, p0);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = 5000000LL;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = b0.x + b0.w + 4.0f;
        ev.u.pointer.y = svb.y + 50.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = 5010000LL;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = 5100000LL;
        ev.u.pointer.clicks = 2u;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = 5110000LL;
        ev.u.pointer.clicks = 2u;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 600.0f, 500.0f, 5120000LL);
        pro_step_frame_(f.ui, 600.0f, 500.0f, 5130000LL);
        LNV_CHECK(rlog.count >= 1u && (rlog.last_before == 0.0f || rlog.last_after == 0.0f));
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* #2, N6, N7, #7: SpinBox/ComboBox actions, RichText FOCUS, ScrollView scroll_to event, Toast props. */
static void test_scan_ts_actions_scrollto_and_toast(void)
{
    ProFx_ f;
    LnvNode sb = {0}, cb = {0}, rt = {0}, sv = {0}, inner = {0}, toast = {0};
    LnvSemanticInfo si;
    TsScrollLog_ slog;
    LnvValue v;
    LnvRichTextSpan span;

    LNV_REQUIRE(pro_fx_init_(&f));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_RICH_TEXT, &rt));
    memset(&span, 0, sizeof(span));
    span.text_utf8 = "link";
    span.text_len = 4u;
    span.link_id = 1u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, rt, &span, 1u));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, rt));

    memset(&slog, 0, sizeof(slog));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_on(f.ui, sv, LNV_UI_EVENT_SCROLL, 0u, ts_on_scroll_, &slog, NULL));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &inner));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, sv, inner));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sv));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TOAST, &toast));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, toast));

    pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000LL);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(sb), &si));
    LNV_CHECK((si.base.actions & (LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_SCROLL_INTO_VIEW)) ==
              (LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_SCROLL_INTO_VIEW));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(sb), LNV_SEM_ACTION_FOCUS, NULL));
    LNV_CHECK(lnv_ui_focused(f.ui).id == sb.id);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &si));
    LNV_CHECK((si.base.actions & (LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_SCROLL_INTO_VIEW)) ==
              (LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_SCROLL_INTO_VIEW));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(cb), LNV_SEM_ACTION_FOCUS, NULL));
    LNV_CHECK(lnv_ui_focused(f.ui).id == cb.id);

    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(rt), LNV_SEM_ACTION_FOCUS, NULL));
    LNV_CHECK(lnv_ui_focused(f.ui).id == rt.id);

    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, 100.0f), false));
    LNV_CHECK(slog.count == 1u && slog.null_args == 0u && fabsf(slog.last_delta.y - 100.0f) < 0.5f);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, sv, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK(slog.count == 1u);

    LNV_CHECK(lnv_node_set_bool(f.ui, toast, LNV_PROP_DISMISSIBLE, false) != LNV_OK);

    /* #15: RTL TabView with icon + closable tab keeps icon clear of close button. */
    {
        LnvNode tab = {0}, pg = {0};
        LnvRect ir, cr;
        LNV_CHECK_OK(lnv_ui_register_widget_tab_view(f.ui));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tab));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tab, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tab, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tab, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pg));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_TAB_VIEW_TITLE, "Tab"));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_TAB_VIEW_ICON_NAME, "settings"));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, pg, LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_append(f.ui, tab, pg));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tab));
        pro_step_frame_(f.ui, 600.0f, 500.0f, 2000000LL);
        memset(&ir, 0, sizeof(ir));
        memset(&cr, 0, sizeof(cr));
        LNV_CHECK(lnv_wtab_tab_rects_for_test_(f.ui, tab, 0u, &ir, &cr));
        LNV_CHECK(ir.w > 0.0f && cr.w > 0.0f);
        LNV_CHECK(ir.x >= cr.x + cr.w - 0.5f);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* ==== The scrollbars that all widgets share (RFC-0037 §4) ==================================== */

typedef struct SbAll_ {
    ProFx_ f;
    LnvNode node, field;
    ScanListModel_ lm;
    ScanTreeModel_ tm;
    ScanPropSource_ ps;
    TsScrollLog_ scrolled;
    TsScrollLog_ selected; /* only the count */
    float top;             /* of the bar */
    int64_t t;
} SbAll_;

static void sb_frame_(SbAll_ *g, int64_t dt)
{
    g->t += dt;
    pro_step_frame_(g->f.ui, 600.0f, 500.0f, g->t);
}

static void sb_send_(SbAll_ *g, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    if (type == LNV_EVENT_POINTER_WHEEL) {
        ev.u.pointer.button = LNV_BUTTON_NONE;
        ev.u.pointer.wheel_y = y > 0.0f ? 200.0f : -200.0f;
        ev.u.pointer.wheel_unit_dip = 48.0f;
        ev.u.pointer.x = lnv_node_window_bounds(g->f.ui, g->node).x + 50.0f;
        ev.u.pointer.y = 60.0f;
    }
    LNV_CHECK_OK(lnv_ui_push_event(g->f.ui, &ev));
}

static bool g_sb_gpu_; /* the next ones can be drawn */
static const LnvUiHostServices *g_sb_host_;

static void sb_open_(SbAll_ *g, LnvWidgetClassId widget, uint32_t style, bool rtl)
{
    LnvUi *ui;
    LnvNode n = {0};
    memset(g, 0, sizeof(*g));
    LNV_REQUIRE(pro_fx_init_all_(&g->f, g_sb_host_, widget == LNV_WIDGET_TEXT_AREA || g_sb_gpu_, g_sb_gpu_));
    ui = g->f.ui;
    g->t = 1000000000LL;
    if (rtl) LNV_CHECK_OK(lnv_node_set_enum(ui, g->f.root, LNV_PROP_DIRECTION, 2u));
    LNV_CHECK_OK(lnv_node_create(ui, widget, &n));
    g->node = n;
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_SCROLL_BAR_STYLE, style));
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_SMOOTH_SCROLL, false));
    if (widget == LNV_WIDGET_LIST_VIEW) {
        LnvListViewDelegate d = lnv_list_view_delegate_default();
        g->lm.base.vtbl = &g_scan_list_vtbl_;
        g->lm.count = 40u;
        d.create_item = scan_create_text_item_;
        d.bind_item = scan_bind_list_item_;
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, n, &d));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, n, &g->lm.base));
    } else if (widget == LNV_WIDGET_TREE_VIEW) {
        LnvTreeViewDelegate d = lnv_tree_view_delegate_default();
        g->tm.base.vtbl = &g_scan_tree_vtbl_;
        g->tm.root_count = 40u;
        d.create_item = scan_create_text_item_;
        d.bind_item = scan_bind_tree_item_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, n, &d));
        LNV_CHECK_OK(lnv_tree_view_set_model(ui, n, &g->tm.base));
    } else if (widget == LNV_WIDGET_TABLE_VIEW) {
        LnvTableCellDelegate d = lnv_table_cell_delegate_default();
        LnvTableColumnDesc cols[2];
        uint32_t i;
        for (i = 0u; i < 2u; ++i) {
            cols[i] = lnv_table_column_desc_default();
            cols[i].column_id = i + 1u;
            cols[i].title_utf8 = "Column";
            cols[i].width_dip = 200.0f;
        }
        g->lm.base.vtbl = &g_scan_list_vtbl_;
        g->lm.count = 40u;
        d.create_cell = scan_create_tbl_cell_;
        d.bind_cell = scan_bind_tbl_cell_;
        LNV_CHECK_OK(lnv_table_view_set_columns(ui, n, cols, 2u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(ui, n, &d));
        LNV_CHECK_OK(lnv_table_view_set_model(ui, n, &g->lm.base));
        g->top = 32.0f; /* below the header */
    } else if (widget == LNV_WIDGET_PROPERTY_GRID) {
        g->ps.base.vtbl = &g_scan_pg_vtbl_;
        g->ps.count = 3u;
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_SHOW_DESCRIPTIONS, false));
        LNV_CHECK_OK(lnv_property_grid_set_source(ui, n, &g->ps.base));
    } else if (widget == LNV_WIDGET_TEXT_AREA) {
        char text[400];
        size_t i;
        for (i = 0u; i + 1u < sizeof(text); ++i) text[i] = i % 8u == 7u ? '\n' : 'x';
        text[i] = '\0';
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, text));
    } else {
        LnvNode c = {0};
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &c));
        LNV_CHECK_OK(lnv_node_set_length(ui, c, LNV_PROP_HEIGHT, lnv_length_dp(900.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, n, c));
    }
    LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_SCROLL, 0u, ts_on_scroll_, &g->scrolled, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_SELECTION_CHANGE, 0u, ts_on_scroll_, &g->selected, NULL));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &g->field));
    LNV_CHECK_OK(lnv_node_append(ui, g->f.root, g->field)); /* below the widget */
    LNV_CHECK_OK(lnv_node_append(ui, g->f.root, n));
    sb_frame_(g, 0);
    LNV_CHECK_OK(lnv_node_focus(ui, g->field, LNV_FOCUS_PROGRAM));
    sb_frame_(g, 16000000LL);
}

static void sb_close_(SbAll_ *g, LnvWidgetClassId widget)
{
    LnvUi *ui = g->f.ui;
    if (widget == LNV_WIDGET_LIST_VIEW) LNV_CHECK_OK(lnv_list_view_set_model(ui, g->node, NULL));
    if (widget == LNV_WIDGET_TREE_VIEW) LNV_CHECK_OK(lnv_tree_view_set_model(ui, g->node, NULL));
    if (widget == LNV_WIDGET_TABLE_VIEW) LNV_CHECK_OK(lnv_table_view_set_model(ui, g->node, NULL));
    if (widget == LNV_WIDGET_PROPERTY_GRID) LNV_CHECK_OK(lnv_property_grid_set_source(ui, g->node, NULL));
    pro_fx_destroy_(&g->f);
}

/* PropertyGrid has no onScroll, and TextArea keeps its position to itself. */
static float sb_at_(const SbAll_ *g)
{
    return g->ps.count != 0u ? scan_get_scroll_(g->f.ui, g->node).y : g->scrolled.last_offset.y;
}

static void sb_click_(SbAll_ *g, float x, float y)
{
    int i;
    sb_send_(g, LNV_EVENT_POINTER_MOVE, x, y);
    sb_send_(g, LNV_EVENT_POINTER_DOWN, x, y);
    sb_send_(g, LNV_EVENT_POINTER_UP, x, y);
    for (i = 0; i < 30; ++i) sb_frame_(g, 16000000LL);
}

static LnvSystemCursor g_sb_cursor_;

static LnvResult sb_set_cursor_(void *user, LnvSystemCursor shape)
{
    LNV_UNUSED(user);
    g_sb_cursor_ = shape;
    return LNV_OK;
}

/* Right to left, the start of a table is at the right end of its lower bar. */
static void test_table_track_right_to_left(void)
{
    SbAll_ g;
    LnvRect b;
    float at;
    sb_open_(&g, LNV_WIDGET_TABLE_VIEW, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC, true);
    b = lnv_node_window_bounds(g.f.ui, g.node);
    LNV_CHECK_NEAR(scan_get_scroll_(g.f.ui, g.node).x, 0.0f, 0.0f);
    sb_click_(&g, b.x + 12.0f, b.y + b.h - 5.0f);
    at = scan_get_scroll_(g.f.ui, g.node).x;
    LNV_CHECK(at > 20.0f);
    sb_click_(&g, b.x + b.w - 20.0f, b.y + b.h - 5.0f);
    LNV_CHECK_NEAR(scan_get_scroll_(g.f.ui, g.node).x, 0.0f, 0.5f);
    sb_close_(&g, LNV_WIDGET_TABLE_VIEW);
}

/* The editor of a property grid ends where its bar begins, and the line between the columns follows the pointer. */
static void test_property_grid_beside_its_bar(void)
{
    SbAll_ g;
    LnvUi *ui;
    LnvRect b;
    LnvNode c;
    LnvValue v;
    float y;
    sb_open_(&g, LNV_WIDGET_PROPERTY_GRID, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC, false);
    ui = g.f.ui;
    b = lnv_node_window_bounds(ui, g.node);
    for (y = 12.0f; y < b.h && !lnv_wpg_active_editor_for_test_(ui, g.node, NULL, NULL); y += 14.0f) {
        sb_click_(&g, b.x + 220.0f, b.y + y);
    }
    LNV_CHECK(lnv_wpg_active_editor_for_test_(ui, g.node, NULL, NULL));
    for (c = lnv_node_first_child(ui, g.node); c.id != 0u; c = lnv_node_next_sibling(ui, c)) {
        LnvRect r = lnv_node_window_bounds(ui, c);
        LNV_CHECK(r.x + r.w <= b.x + b.w - 7.5f);
    }
    LNV_CHECK_OK(lnv_node_set_float(ui, g.node, LNV_PROP_NAME_COLUMN_RATIO, 0.5f));
    sb_frame_(&g, 16000000LL);
    sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 146.0f, b.y + 60.0f);
    sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + 146.0f, b.y + 60.0f);
    sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 120.0f, b.y + 60.0f);
    sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + 120.0f, b.y + 60.0f);
    sb_frame_(&g, 16000000LL);
    LNV_CHECK_OK(lnv_node_get(ui, g.node, LNV_PROP_NAME_COLUMN_RATIO, &v));
    LNV_CHECK_NEAR(v.u.f, 120.0f / 292.0f, 0.002f);
    sb_close_(&g, LNV_WIDGET_PROPERTY_GRID);
}

/* A text area as high as its lines has room for a lower bar below them; the bar has the arrow as its cursor, and is
 * there at once when motion is reduced. */
static void test_text_area_and_its_bars(void)
{
    LnvUiHostServices hs;
    float high[3] = {0.0f, 0.0f, 0.0f};
    LnvNode ta = {0}, col = {0};
    LnvEvent ev;
    int64_t deadline = 0;
    uint32_t style;
    ProFx_ f;
    int i;
    for (style = LNV_PROP_SCROLL_BAR_STYLE_CLASSIC; style <= LNV_PROP_SCROLL_BAR_STYLE_OVERLAY; ++style) {
        LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, ta, LNV_PROP_WORD_WRAP, false));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, ta, LNV_PROP_SCROLL_BAR_STYLE, style));
        LNV_CHECK_OK(lnv_node_append(f.ui, col, ta));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, col));
        for (i = 0; i < 3; ++i) pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000000LL + (int64_t)i * 16000000LL);
        high[style] = lnv_node_window_bounds(f.ui, ta).h;
        pro_fx_destroy_(&f);
    }
    LNV_CHECK_NEAR(high[LNV_PROP_SCROLL_BAR_STYLE_CLASSIC], high[LNV_PROP_SCROLL_BAR_STYLE_OVERLAY] + 8.0f, 0.1f);

    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.set_cursor = sb_set_cursor_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &hs, true));
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, ta, LNV_PROP_TEXT, "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl"));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, ta, LNV_PROP_CURSOR, LNV_CURSOR_TEXT));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, ta, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    for (i = 0; i < 3; ++i) pro_step_frame_(f.ui, 600.0f, 500.0f, 1000000000LL + (int64_t)i * 16000000LL);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 1048000000LL;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.y = 40.0f;
    for (i = 0; i < 3; ++i) { /* over the text, over the bar, and back */
        ev.u.pointer.x = i == 1 ? 195.0f : 50.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 600.0f, 500.0f, 1048000000LL + (int64_t)i * 16000000LL);
        LNV_CHECK_EQ_INT((int)g_sb_cursor_, (int)(i == 1 ? LNV_CURSOR_DEFAULT : LNV_CURSOR_TEXT));
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    }
    /* The thumb is let go over the text: the bar does not wait for the pointer to move before it goes. */
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    for (i = 0; i < 4; ++i) {
        static const LnvEventType types[4] = {LNV_EVENT_POINTER_MOVE, LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_MOVE,
                                              LNV_EVENT_POINTER_UP};
        ev.type = types[i];
        ev.u.pointer.x = i < 2 ? 195.0f : 50.0f;
        ev.u.pointer.y = i < 2 ? 10.0f : 30.0f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 600.0f, 500.0f, 1100000000LL + (int64_t)i * 16000000LL);
        LNV_CHECK(lnv_uisb_hit_(f.ui, lnv_ui_get_node_(f.ui, ta), lnv_vec2(195.0f, 40.0f)));
    }
    for (i = 0; i < 60; ++i) pro_step_frame_(f.ui, 600.0f, 500.0f, 1164000000LL + (int64_t)i * 16000000LL);
    LNV_CHECK(!lnv_uisb_hit_(f.ui, lnv_ui_get_node_(f.ui, ta), lnv_vec2(195.0f, 40.0f)));
    pro_fx_destroy_(&f);
}

/* In each widget the bar goes to both ends and back, and what is under it notices nothing. */
static void test_every_scrollbar_drags(void)
{
    static const struct { LnvWidgetClassId id; const char *name; } all[] = {
        {LNV_WIDGET_SCROLL_VIEW, "ScrollView"},     {LNV_WIDGET_LIST_VIEW, "ListView"},
        {LNV_WIDGET_TREE_VIEW, "TreeView"},         {LNV_WIDGET_TABLE_VIEW, "TableView"},
        {LNV_WIDGET_PROPERTY_GRID, "PropertyGrid"}, {LNV_WIDGET_TEXT_AREA, "TextArea"},
    };
    uint32_t i, style, rtl;
    for (i = 0u; i < sizeof(all) / sizeof(all[0]); ++i) {
        for (style = 1u; style <= 2u; ++style) {
            for (rtl = 0u; rtl < 2u; ++rtl) {
                SbAll_ g;
                LnvRect b;
                float x, top, end;
                int n;
                int failed = lnv_test_current_failed();
                sb_open_(&g, all[i].id, style, rtl != 0u);
                b = lnv_node_window_bounds(g.f.ui, g.node);
                x = b.x + b.w - 5.0f;
                top = b.y + g.top + 6.0f;

                for (n = 0; n < 12; ++n) sb_send_(&g, LNV_EVENT_POINTER_WHEEL, 0.0f, -1.0f); /* a page at a time */
                sb_frame_(&g, 16000000LL);
                end = sb_at_(&g);
                LNV_CHECK(end > 20.0f);
                for (n = 0; n < 12; ++n) sb_send_(&g, LNV_EVENT_POINTER_WHEEL, 0.0f, 1.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(sb_at_(&g), 0.0f, 0.0f);

                /* The pointer comes in from the content, which shows an overlay bar. */
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 40.0f, top);
                sb_frame_(&g, 16000000LL);
                sb_frame_(&g, 16000000LL);
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, x, top);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(sb_at_(&g), 0.0f, 0.0f); /* the thumb is there: nothing moves */
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, x, b.y + b.h + 100.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(sb_at_(&g), end, 0.01f);
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, x, top);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(sb_at_(&g), 0.0f, 0.01f);
                sb_send_(&g, LNV_EVENT_POINTER_UP, x, top);
                sb_frame_(&g, 16000000LL);

                /* A click on the track below the thumb goes on by a page; the button up ends it. */
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, x, b.y + b.h - 20.0f);
                sb_send_(&g, LNV_EVENT_POINTER_UP, x, b.y + b.h - 20.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK(sb_at_(&g) > 10.0f);
                LNV_CHECK_EQ_U64(g.selected.count, 0u);
                LNV_CHECK_EQ_U64(lnv_ui_focused(g.f.ui).id, g.field.id); /* a text field keeps the focus */
                sb_close_(&g, all[i].id);
                if (lnv_test_current_failed() != failed) {
                    (void)printf("  in %s, style %u, %s\n", all[i].name, style, rtl != 0u ? "right to left" : "left to right");
                }
            }
        }
    }
}

/* A classic bar takes 8 DIP from what is beside it; an overlay bar and none take nothing. */
static void test_scrollbar_room(void)
{
    static const LnvWidgetClassId all[] = {LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_LIST_VIEW};
    uint32_t i, style;
    for (i = 0u; i < 2u; ++i) {
        for (style = 0u; style <= 2u; ++style) {
            SbAll_ g;
            LnvNode kid;
            bool list = all[i] == LNV_WIDGET_LIST_VIEW, classic = style == 1u || (style == 0u && list);
            float full = list ? 298.0f : 300.0f; /* a list has a border */
            sb_open_(&g, all[i], style, false);
            kid = lnv_node_first_child(g.f.ui, g.node);
            LNV_CHECK_NEAR(lnv_node_window_bounds(g.f.ui, kid).w, classic ? full - 8.0f : full, 0.0f);
            if (list) {
                LNV_CHECK_OK(lnv_node_set_enum(g.f.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u)); /* never */
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(lnv_node_window_bounds(g.f.ui, kid).w, full, 0.0f);
            }
            sb_close_(&g, all[i]);
        }
    }
}

/* A text that does not wrap has two bars; the corner between them belongs to neither. */
static void test_text_area_bar_corner(void)
{
    SbAll_ g;
    LnvRect b, r;
    uint32_t total = 0u;
    char text[600];
    float end, travel;
    size_t i;
    for (i = 0u; i + 1u < sizeof(text); ++i) text[i] = i >= 300u && i % 8u == 7u ? '\n' : 'x';
    text[i] = '\0';
    sb_open_(&g, LNV_WIDGET_TEXT_AREA, 1u, false);
    LNV_CHECK_OK(lnv_node_set_bool(g.f.ui, g.node, LNV_PROP_WORD_WRAP, false));
    LNV_CHECK_OK(lnv_node_set_string(g.f.ui, g.node, LNV_PROP_TEXT, text));
    sb_frame_(&g, 16000000LL);
    /* A line is laid out when it is drawn or asked for. */
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(g.f.ui, lnv_semantic_id_node(g.node), 200u, 210u, &r, 1u, &total));
    b = lnv_node_window_bounds(g.f.ui, g.node);
    sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + b.w - 4.0f, b.y + b.h - 4.0f);
    sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + b.w - 4.0f, b.y + b.h - 4.0f);
    sb_frame_(&g, 16000000LL);
    LNV_CHECK_EQ_U64(g.scrolled.count, 0u);
    sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + b.w - 14.0f, b.y + b.h - 4.0f); /* the end of the lower bar */
    sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + b.w - 14.0f, b.y + b.h - 4.0f);
    sb_frame_(&g, 16000000LL);
    LNV_CHECK_EQ_U64(g.scrolled.count, 1u);
    LNV_CHECK(g.scrolled.last_offset.x > 100.0f);
    LNV_CHECK_NEAR(g.scrolled.last_offset.y, 0.0f, 0.0f);

    /* The lower bar ends at the corner: that decides how far its thumb has to go. */
    LNV_CHECK_OK(lnv_text_area_set_text(g.f.ui, g.node, text, sizeof(text) - 1u));
    sb_frame_(&g, 16000000LL);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(g.f.ui, lnv_semantic_id_node(g.node), 200u, 210u, &r, 1u, &total));
    sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + 10.0f, b.y + b.h - 4.0f);
    sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 1000.0f, b.y + b.h - 4.0f);
    sb_frame_(&g, 16000000LL);
    end = g.scrolled.last_offset.x;
    sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 60.0f, b.y + b.h - 4.0f);
    sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + 60.0f, b.y + b.h - 4.0f);
    sb_frame_(&g, 16000000LL);
    /* 290: without the border and the other bar. 272: that without the padding, and room for the caret. */
    travel = 290.0f - 290.0f * 272.0f / (272.0f + end);
    LNV_CHECK_NEAR(g.scrolled.last_offset.x, 50.0f * end / travel, 1.0f);
    sb_close_(&g, LNV_WIDGET_TEXT_AREA);
}

/* An overlay bar takes no clicks before it can be seen; one that is set to `always` can be seen from the start. */
static void test_overlay_bar_always(void)
{
    uint32_t always;
    for (always = 0u; always < 2u; ++always) {
        SbAll_ g;
        LnvRect b;
        sb_open_(&g, LNV_WIDGET_LIST_VIEW, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY, false);
        LNV_CHECK_OK(lnv_node_set_enum(g.f.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, always));
        sb_frame_(&g, 2000000000LL);
        sb_frame_(&g, 2000000000LL);
        b = lnv_node_window_bounds(g.f.ui, g.node);
        sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + b.w - 5.0f, b.y + b.h - 20.0f); /* below the thumb: a page */
        sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + b.w - 5.0f, b.y + b.h - 20.0f);
        sb_frame_(&g, 16000000LL);
        LNV_CHECK_EQ_U64(g.scrolled.count, always);
        LNV_CHECK_EQ_U64(g.selected.count, 1u - always); /* a row, then */
        sb_close_(&g, LNV_WIDGET_LIST_VIEW);
    }
}

/* The thumb of the bar at the bottom is where the content is seen, also when columns begin at the right. */
static void test_table_scrollbar_at_the_bottom(void)
{
    uint32_t rtl;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        SbAll_ g;
        LnvRect b;
        float y, near_x, far_x;
        sb_open_(&g, LNV_WIDGET_TABLE_VIEW, 1u, rtl != 0u);
        b = lnv_node_window_bounds(g.f.ui, g.node);
        y = b.y + b.h - 5.0f;
        near_x = rtl != 0u ? b.x + b.w - 40.0f : b.x + 30.0f; /* where the first column is */
        far_x = rtl != 0u ? b.x - 50.0f : b.x + b.w + 50.0f;
        sb_send_(&g, LNV_EVENT_POINTER_DOWN, near_x, y);
        sb_send_(&g, LNV_EVENT_POINTER_MOVE, far_x, y);
        sb_frame_(&g, 16000000LL);
        LNV_CHECK_NEAR(g.scrolled.last_offset.x, 108.0f, 3.0f); /* 400 wide in 300 less the other bar */
        sb_send_(&g, LNV_EVENT_POINTER_MOVE, near_x, y);
        sb_send_(&g, LNV_EVENT_POINTER_UP, near_x, y);
        sb_frame_(&g, 16000000LL);
        LNV_CHECK_NEAR(g.scrolled.last_offset.x, 0.0f, 0.01f);
        LNV_CHECK_NEAR(g.scrolled.last_offset.y, 0.0f, 0.0f);

        /* The corner between the two bars is no row. */
        g.selected.count = 0u;
        sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + b.w - 5.0f, y);
        sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + b.w - 5.0f, y);
        sb_frame_(&g, 16000000LL);
        LNV_CHECK_EQ_U64(g.selected.count, 0u);
        sb_send_(&g, LNV_EVENT_POINTER_DOWN, near_x, y - 40.0f);
        sb_send_(&g, LNV_EVENT_POINTER_UP, near_x, y - 40.0f);
        sb_frame_(&g, 16000000LL);
        LNV_CHECK_EQ_U64(g.selected.count, 1u);
        sb_close_(&g, LNV_WIDGET_TABLE_VIEW);
    }
}

/* ==== contentInsets of every widget that scrolls (RFC-0037 §5) =============================== */

#define CI_L_ 12.0f
#define CI_T_ 30.0f
#define CI_R_ 20.0f
#define CI_B_ 40.0f

static const struct { LnvWidgetClassId id; const char *name; uint32_t rows; } g_ci_all_[] = {
    {LNV_WIDGET_SCROLL_VIEW, "ScrollView", 2u},     {LNV_WIDGET_LIST_VIEW, "ListView", 40u},
    {LNV_WIDGET_TREE_VIEW, "TreeView", 40u},        {LNV_WIDGET_TABLE_VIEW, "TableView", 40u},
    {LNV_WIDGET_PROPERTY_GRID, "PropertyGrid", 5u}, {LNV_WIDGET_TEXT_AREA, "TextArea", 50u},
};
#define CI_COUNT_ (sizeof(g_ci_all_) / sizeof(g_ci_all_[0]))

static void ci_open_(SbAll_ *g, LnvWidgetClassId widget, uint32_t style, bool rtl)
{
    sb_open_(g, widget, style, rtl);
    if (widget == LNV_WIDGET_PROPERTY_GRID) { /* five rows that do not fit */
        LNV_CHECK_OK(lnv_node_set_length(g->f.ui, g->node, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
        LNV_CHECK_OK(lnv_node_set_float(g->f.ui, g->node, LNV_PROP_ROW_HEIGHT, 70.0f));
    }
    sb_frame_(g, 16000000LL);
}

static void ci_insets_(SbAll_ *g, float left, float top, float right, float bottom)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(left, top, right, bottom);
    LNV_CHECK_OK(lnv_node_set(g->f.ui, g->node, LNV_PROP_CONTENT_INSETS, &v));
    sb_frame_(g, 16000000LL);
}

static float ci_at_(const SbAll_ *g, LnvWidgetClassId widget)
{
    return widget == LNV_WIDGET_TEXT_AREA ? g->scrolled.last_offset.y : scan_get_scroll_(g->f.ui, g->node).y;
}

/* `dy` DIP further on, as two fingers would do it. */
static void ci_wheel_(SbAll_ *g, float dx, float dy)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = lnv_node_window_bounds(g->f.ui, g->node).x + 50.0f;
    ev.u.pointer.y = 60.0f;
    ev.u.pointer.wheel_x = dx;
    ev.u.pointer.wheel_y = -dy;
    ev.u.pointer.wheel_unit_dip = 1.0f;
    ev.u.pointer.wheel_flags = LNV_WHEEL_PRECISE;
    LNV_CHECK_OK(lnv_ui_push_event(g->f.ui, &ev));
    sb_frame_(g, 16000000LL);
    sb_frame_(g, 16000000LL);
}

static void ci_key_(SbAll_ *g, LnvKey key, LnvKeyMods mods)
{
    g->t += 16000000LL;
    ts_push_key_(g->f.ui, key, mods, g->t);
    sb_frame_(g, 16000000LL);
}

static LnvNode ci_child_(const SbAll_ *g, const char *text)
{
    LnvNode c = lnv_node_first_child(g->f.ui, g->node);
    for (; c.id != 0u; c = lnv_node_next_sibling(g->f.ui, c)) {
        LnvValue v, shown;
        if (lnv_node_get(g->f.ui, c, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL &&
            strcmp(v.u.str.ptr, text) == 0 && lnv_node_get(g->f.ui, c, LNV_PROP_VISIBILITY, &shown) == LNV_OK &&
            shown.u.bits == 0u) {
            break;
        }
    }
    return c;
}

/* Row `i` as the screen reader is told of it, in the window; w = 0: there is none. ScrollView has a first and a last. */
static LnvRect ci_row_(const SbAll_ *g, LnvWidgetClassId widget, uint32_t i, bool *out_selected)
{
    LnvUi *ui = g->f.ui;
    LnvRect r = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId id = lnv_semantic_id_virtual(g->node, i + 1u);
    if (out_selected != NULL) *out_selected = false;
    if (widget == LNV_WIDGET_SCROLL_VIEW) {
        r = lnv_node_window_bounds(ui, lnv_node_first_child(ui, g->node));
        if (i > 0u) r.y += r.h - 28.0f;
        r.h = 28.0f;
        return r;
    }
    if (widget == LNV_WIDGET_TEXT_AREA) {
        uint32_t n = 0u;
        LnvRect rs[2];
        if (lnv_ui_semantic_text_rects(ui, lnv_semantic_id_node(g->node), i * 8u, i * 8u + 7u, rs, 2u, &n) == LNV_OK &&
            n == 1u) {
            r = rs[0];
        }
        return r;
    }
    if (widget == LNV_WIDGET_LIST_VIEW) {
        char name[32];
        LnvNode c;
        (void)snprintf(name, sizeof(name), "Row %u", i);
        c = ci_child_(g, name);
        if (c.id == 0u) return r;
        id = lnv_semantic_id_node(c);
    }
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, id, &info));
    if (out_selected != NULL) *out_selected = (info.base.states & LNV_SEM_STATE_SELECTED) != 0u;
    return info.bounds_dip;
}

static uint32_t ci_selected_(const SbAll_ *g, LnvWidgetClassId widget, uint32_t rows)
{
    uint32_t i;
    for (i = 0u; i < rows; ++i) {
        bool sel;
        (void)ci_row_(g, widget, i, &sel);
        if (sel) return i;
    }
    return UINT32_MAX;
}

/* The rows of a table are as wide as the table, as the cells move sideways. */
static bool ci_side_(LnvWidgetClassId widget, LnvRect with, LnvRect without, bool rtl)
{
    bool left = fabsf(with.x - (without.x + CI_L_)) < 0.01f;
    bool right = fabsf(with.x + with.w - (without.x + without.w - CI_R_)) < 0.01f;
    if (widget == LNV_WIDGET_TABLE_VIEW || widget == LNV_WIDGET_TEXT_AREA) return rtl ? right : left;
    return left && right;
}

static LnvRect ci_first_cell_(const SbAll_ *g, LnvWidgetClassId widget, LnvRect row)
{
    return widget == LNV_WIDGET_TABLE_VIEW ? lnv_node_window_bounds(g->f.ui, ci_child_(g, "R0C1")) : row;
}

/* The first row comes out from under the top inset at the start, the last one from under the bottom inset at the end, by
 * wheel, bar and semantic action; the bar begins and ends with the insets, and a page is what is left between them. */
static void test_insets_ends(void)
{
    uint32_t i, style, rtl;
    for (i = 0u; i < CI_COUNT_; ++i) {
        for (style = 1u; style <= 2u; ++style) {
            for (rtl = 0u; rtl < 2u; ++rtl) {
                LnvWidgetClassId id = g_ci_all_[i].id;
                uint32_t last = g_ci_all_[i].rows - 1u;
                SbAll_ g;
                LnvRect b, first, cell, bottom, r;
                LnvSemanticInfo before = lnv_semantic_info_init(), after = lnv_semantic_info_init();
                LnvValue pct;
                float end, page, x;
                int failed = lnv_test_current_failed();
                ci_open_(&g, id, style, rtl != 0u);
                b = lnv_node_window_bounds(g.f.ui, g.node);
                first = ci_row_(&g, id, 0u, NULL);
                cell = ci_first_cell_(&g, id, first);
                LNV_CHECK(first.w > 0.0f);
                LNV_CHECK_OK(lnv_ui_semantic_info(g.f.ui, lnv_semantic_id_node(g.node), &before));
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 40.0f, b.y + 100.0f);
                sb_frame_(&g, 16000000LL);
                sb_frame_(&g, 16000000LL);
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, b.x + b.w - 5.0f, b.y + b.h - 20.0f);
                sb_send_(&g, LNV_EVENT_POINTER_UP, b.x + b.w - 5.0f, b.y + b.h - 20.0f);
                sb_frame_(&g, 16000000LL);
                page = ci_at_(&g, id);
                ci_wheel_(&g, 0.0f, 5000.0f);
                end = ci_at_(&g, id);
                bottom = ci_row_(&g, id, last, NULL);
                LNV_CHECK(end > 20.0f && bottom.w > 0.0f);

                /* At the end, the end moves on, but the position does not. */
                ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
                LNV_CHECK_NEAR(ci_at_(&g, id), end, 0.01f);
                ci_wheel_(&g, 0.0f, 5000.0f);
                LNV_CHECK_NEAR(ci_at_(&g, id), end + CI_T_ + CI_B_, 0.05f);
                end = ci_at_(&g, id);
                r = ci_row_(&g, id, last, NULL);
                LNV_CHECK_NEAR(r.y + r.h, bottom.y + bottom.h - CI_B_, 0.05f);
                LNV_CHECK_OK(lnv_ui_semantic_info(g.f.ui, lnv_semantic_id_node(g.node), &after));
                LNV_CHECK_NEAR(after.scroll_v_percent, 100.0f, 0.01f);
                ci_wheel_(&g, 0.0f, -5000.0f);
                LNV_CHECK_NEAR(ci_at_(&g, id), 0.0f, 0.0f);
                r = ci_row_(&g, id, 0u, NULL);
                LNV_CHECK_NEAR(r.y, first.y + CI_T_, 0.05f);
                LNV_CHECK(ci_side_(id, ci_first_cell_(&g, id, r), cell, rtl != 0u));
                /* view / content, and 0.9 of the view is a page */
                LNV_CHECK_NEAR(after.scroll_v_view_percent / before.scroll_v_view_percent,
                               (page / 0.9f - CI_T_ - CI_B_) / (page / 0.9f), 0.01f);

                memset(&pct, 0, sizeof(pct));
                pct.type = LNV_VALUE_POINT;
                pct.u.vec2 = lnv_vec2(-1.0f, 100.0f);
                LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.f.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &pct));
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(ci_at_(&g, id), end, 0.05f);
                pct.u.vec2.y = 0.0f;
                LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.f.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &pct));
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(ci_at_(&g, id), 0.0f, 0.0f);

                /* The bar is beside the right inset and starts below the top one. */
                x = b.x + b.w - 5.0f - CI_R_;
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, b.x + 40.0f, b.y + 100.0f);
                sb_frame_(&g, 16000000LL);
                sb_frame_(&g, 16000000LL);
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, x, b.y + g.top + CI_T_ + 6.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(ci_at_(&g, id), 0.0f, 0.0f);
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, x, b.y + b.h + 100.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(ci_at_(&g, id), end, 0.05f);
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, x, b.y + g.top + CI_T_ + 6.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(ci_at_(&g, id), 0.0f, 0.01f);
                sb_send_(&g, LNV_EVENT_POINTER_UP, x, b.y + g.top + CI_T_ + 6.0f);
                sb_frame_(&g, 16000000LL);
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, x, b.y + b.h - CI_B_ - 20.0f);
                sb_send_(&g, LNV_EVENT_POINTER_UP, x, b.y + b.h - CI_B_ - 20.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_NEAR(ci_at_(&g, id), page - 0.9f * (CI_T_ + CI_B_), 0.1f);
                /* No bar in the insets. */
                ci_wheel_(&g, 0.0f, -5000.0f);
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, x, b.y + g.top + 6.0f);
                sb_send_(&g, LNV_EVENT_POINTER_MOVE, x, b.y + b.h + 100.0f);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK(ci_at_(&g, id) < 0.5f * end);
                sb_send_(&g, LNV_EVENT_POINTER_UP, x, b.y + b.h + 100.0f);
                sb_frame_(&g, 16000000LL);
                sb_close_(&g, id);
                if (lnv_test_current_failed() != failed) {
                    (void)printf("  in %s, style %u, %s\n", g_ci_all_[i].name, style, rtl != 0u ? "right to left" : "left to right");
                }
            }
        }
    }
}

/* The row that the keyboard goes to stops between the insets, and a page is as many rows as fit there. */
static void test_insets_keyboard(void)
{
    uint32_t i, rtl;
    for (i = 1u; i < CI_COUNT_; ++i) {
        for (rtl = 0u; rtl < 2u; ++rtl) {
            LnvWidgetClassId id = g_ci_all_[i].id;
            uint32_t rows = g_ci_all_[i].rows, k;
            LnvKeyMods mod = id == LNV_WIDGET_TEXT_AREA ? LNV_MOD_PRIMARY : 0u;
            SbAll_ g;
            LnvRect first, bottom, r;
            float top_y, bottom_y;
            int failed = lnv_test_current_failed();
            ci_open_(&g, id, 2u, rtl != 0u);
            first = ci_row_(&g, id, 0u, NULL);
            ci_wheel_(&g, 0.0f, 5000.0f);
            bottom = ci_row_(&g, id, rows - 1u, NULL);
            top_y = first.y + CI_T_;
            bottom_y = bottom.y + bottom.h - CI_B_;
            ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
            LNV_CHECK_OK(lnv_node_focus(g.f.ui, g.node, LNV_FOCUS_TAB));

            ci_key_(&g, LNV_KEY_END, mod);
            r = ci_row_(&g, id, rows - 1u, NULL);
            LNV_CHECK_NEAR(r.y + r.h, bottom_y, 4.0f); /* a caret is not as high as its line */
            ci_key_(&g, LNV_KEY_HOME, mod);
            r = ci_row_(&g, id, 0u, NULL);
            LNV_CHECK_NEAR(r.y, top_y, 0.05f);
            for (k = 1u; k < rows; ++k) {
                ci_key_(&g, LNV_KEY_DOWN, 0u);
                r = ci_row_(&g, id, k, NULL);
                LNV_CHECK(r.w > 0.0f && r.y >= top_y - 0.05f && r.y + r.h <= bottom_y + 4.0f);
            }
            for (k = rows - 1u; k-- > 0u;) {
                ci_key_(&g, LNV_KEY_UP, 0u);
                r = ci_row_(&g, id, k, NULL);
                LNV_CHECK(r.w > 0.0f && r.y >= top_y - 4.0f && r.y + r.h <= bottom_y + 0.05f);
            }
            if (id != LNV_WIDGET_TEXT_AREA) {
                uint32_t page = (uint32_t)floorf((bottom_y - top_y) / first.h);
                uint32_t from = id == LNV_WIDGET_PROPERTY_GRID ? 2u : 20u;
                for (k = 0u; k < from; ++k) ci_key_(&g, LNV_KEY_DOWN, 0u);
                LNV_CHECK_EQ_U64(ci_selected_(&g, id, rows), from);
                ci_key_(&g, LNV_KEY_PAGEDOWN, 0u);
                LNV_CHECK_EQ_U64(ci_selected_(&g, id, rows), from + page);
                ci_key_(&g, LNV_KEY_PAGEUP, 0u);
                LNV_CHECK_EQ_U64(ci_selected_(&g, id, rows), from);
            }
            sb_close_(&g, id);
            if (lnv_test_current_failed() != failed) {
                (void)printf("  in %s, %s\n", g_ci_all_[i].name, rtl != 0u ? "right to left" : "left to right");
            }
        }
    }
}

/* Rows are there and can be clicked where the insets are; what is hit is what is there. */
static void test_insets_rows_behind(void)
{
    uint32_t i, k;
    for (i = 1u; i < CI_COUNT_; ++i) {
        LnvWidgetClassId id = g_ci_all_[i].id;
        SbAll_ g;
        LnvRect first, bottom;
        float y[3], pitch;
        int failed = lnv_test_current_failed();
        ci_open_(&g, id, 2u, false);
        first = ci_row_(&g, id, 0u, NULL);
        pitch = ci_row_(&g, id, 1u, NULL).y - first.y; /* of lines: they are drawn less high than they are apart */
        ci_wheel_(&g, 0.0f, 5000.0f);
        bottom = ci_row_(&g, id, g_ci_all_[i].rows - 1u, NULL);
        ci_wheel_(&g, 0.0f, -5000.0f);
        ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
        ci_wheel_(&g, 0.0f, 60.0f);
        LNV_CHECK_NEAR(ci_at_(&g, id), 60.0f, 0.01f);
        y[0] = first.y + 5.0f;                       /* under the top inset */
        y[1] = bottom.y + bottom.h - 0.5f * CI_B_;   /* under the bottom one */
        for (y[2] = first.y + CI_T_ - 62.0f; y[2] < first.y + CI_T_; y[2] += pitch) { } /* right before a row ends */
        for (k = 0u; k < 3u; ++k) {
            /* The content is 60 DIP further up than the insets have moved it down. */
            uint32_t row = (uint32_t)floorf((y[k] - (first.y + CI_T_ - 60.0f)) / pitch);
            LnvRect r = ci_row_(&g, id, row, NULL);
            LnvVec2 pt = lnv_vec2(first.x + 60.0f, y[k]);
            LNV_CHECK(r.w > 0.0f && r.y <= y[k] && r.y + pitch > y[k]);
            if (id == LNV_WIDGET_TEXT_AREA) {
                uint32_t at = 0u;
                LnvTextRange sel;
                LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(g.f.ui, lnv_semantic_id_node(g.node), pt, &at));
                LNV_CHECK_EQ_U64(at / 8u, row);
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, pt.x, pt.y);
                sb_send_(&g, LNV_EVENT_POINTER_UP, pt.x, pt.y);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_OK(lnv_text_area_get_selection(g.f.ui, g.node, &sel));
                LNV_CHECK_EQ_U64(sel.start_byte / 8u, row);
            } else {
                LnvSemanticId hit = lnv_ui_semantic_hit_test(g.f.ui, pt);
                char name[32];
                (void)snprintf(name, sizeof(name), id == LNV_WIDGET_TREE_VIEW ? "Node %u" :
                               (id == LNV_WIDGET_TABLE_VIEW ? "R%uC1" : "Row %u"), id == LNV_WIDGET_TREE_VIEW ? row + 1u : row);
                if (id == LNV_WIDGET_LIST_VIEW) LNV_CHECK_EQ_U64(hit.node.id, ci_child_(&g, name).id);
                else LNV_CHECK_EQ_U64(hit.sub_id, row + 1u);
                if (id != LNV_WIDGET_PROPERTY_GRID) { /* which has no nodes for its rows */
                    LnvRect c = lnv_node_window_bounds(g.f.ui, ci_child_(&g, name));
                    LNV_CHECK(c.h > 0.0f && c.y >= r.y - 0.01f && c.y + c.h <= r.y + r.h + 0.01f);
                }
                sb_send_(&g, LNV_EVENT_POINTER_DOWN, pt.x, pt.y);
                sb_send_(&g, LNV_EVENT_POINTER_UP, pt.x, pt.y);
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_EQ_U64(ci_selected_(&g, id, g_ci_all_[i].rows), row);
            }
            ci_wheel_(&g, 0.0f, -5000.0f); /* a click may bring the row out */
            ci_wheel_(&g, 0.0f, 60.0f);
        }
        /* A panel at the side does not hide where a row begins: beside it there is nothing to hit. */
        if (id == LNV_WIDGET_TREE_VIEW || id == LNV_WIDGET_PROPERTY_GRID || id == LNV_WIDGET_LIST_VIEW) {
            LnvSemanticId hit = lnv_ui_semantic_hit_test(g.f.ui, lnv_vec2(first.x + 4.0f, first.y + CI_T_ + 5.0f));
            LNV_CHECK(hit.node.id == g.node.id && hit.sub_id == 0u);
        }
        sb_close_(&g, id);
        if (lnv_test_current_failed() != failed) (void)printf("  in %s\n", g_ci_all_[i].name);
    }
}

static void test_insets_and_classic_bars(void)
{
    SbAll_ g;
    LnvUi *ui;
    LnvNode box = {0}, child;
    LnvRect b, r;
    LnvSemanticId kids[64];
    uint32_t n, i, row = 20u;
    bool seen = false;

    /* The bar at the bottom takes the room that the height needs, so that there are two. */
    ci_open_(&g, LNV_WIDGET_SCROLL_VIEW, 1u, false);
    ui = g.f.ui;
    child = lnv_node_first_child(ui, g.node);
    LNV_CHECK_OK(lnv_node_set_enum(ui, g.node, LNV_PROP_SCROLL_X, 1u));
    LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_WIDTH, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_HEIGHT, lnv_length_dp(146.0f)));
    sb_frame_(&g, 16000000LL);
    ci_wheel_(&g, 5000.0f, 5000.0f);
    LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).x, 208.0f, 0.01f);
    LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).y, 4.0f, 0.01f);
    sb_close_(&g, LNV_WIDGET_SCROLL_VIEW);

    /* A panel at the bottom goes while the view is at its end: what is brought into view then is there at once. */
    ci_open_(&g, LNV_WIDGET_SCROLL_VIEW, 1u, false);
    ui = g.f.ui;
    child = lnv_node_first_child(ui, g.node);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &box));
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, child, box));
    ci_insets_(&g, 0.0f, 0.0f, 0.0f, 120.0f);
    ci_wheel_(&g, 0.0f, 5000.0f);
    LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).y, 870.0f, 0.01f);
    ci_insets_(&g, 0.0f, 0.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_scroll_into_view(ui, box, false));
    sb_frame_(&g, 16000000LL);
    b = lnv_node_window_bounds(ui, g.node);
    r = lnv_node_window_bounds(ui, box);
    LNV_CHECK_NEAR(r.y, b.y, 0.01f);
    sb_close_(&g, LNV_WIDGET_SCROLL_VIEW);

    /* With an inset at the bottom there are cells below the bar, too: also a row that shows only there is in view. */
    ci_open_(&g, LNV_WIDGET_TABLE_VIEW, 1u, false);
    ui = g.f.ui;
    ci_insets_(&g, 0.0f, 0.0f, 0.0f, 40.0f);
    b = lnv_node_window_bounds(ui, g.node);
    r = ci_row_(&g, LNV_WIDGET_TABLE_VIEW, row, NULL);
    ci_wheel_(&g, 0.0f, r.y - (b.y + b.h - 4.0f));
    r = ci_row_(&g, LNV_WIDGET_TABLE_VIEW, row, NULL);
    LNV_CHECK_NEAR(r.y, b.y + b.h - 4.0f, 0.01f);
    LNV_CHECK(ci_child_(&g, "R20C1").id != 0u);
    n = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(g.node), kids, 64u);
    for (i = 0u; i < n && i < 64u; ++i) seen = seen || kids[i].sub_id == row + 1u;
    LNV_CHECK(seen);
    sb_close_(&g, LNV_WIDGET_TABLE_VIEW);
}

/* Content and insets together decide whether there is anything to scroll; a view that changes its size stays in range. */
static void test_insets_size_of_the_view(void)
{
    uint32_t i;
    for (i = 0u; i < CI_COUNT_; ++i) {
        LnvWidgetClassId id = g_ci_all_[i].id;
        uint32_t last = g_ci_all_[i].rows - 1u;
        SbAll_ g;
        LnvUi *ui;
        LnvRect bottom, r;
        float end;
        int failed = lnv_test_current_failed(), k;
        ci_open_(&g, id, 2u, false);
        ui = g.f.ui;
        ci_wheel_(&g, 0.0f, 5000.0f);
        end = ci_at_(&g, id);
        bottom = ci_row_(&g, id, last, NULL);
        ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
        ci_wheel_(&g, 0.0f, 5000.0f);

        for (k = 0; k < 2; ++k) { /* higher: it goes back with the end; lower: the end is further away */
            float h = k == 0 ? 190.0f : 110.0f;
            LNV_CHECK_OK(lnv_node_set_length(ui, g.node, LNV_PROP_HEIGHT, lnv_length_dp(h)));
            sb_frame_(&g, 16000000LL);
            sb_frame_(&g, 16000000LL);
            if (id == LNV_WIDGET_TEXT_AREA) ci_wheel_(&g, 0.0f, -1.0f); /* or it only notices when it is drawn */
            if (k == 1 || id == LNV_WIDGET_TEXT_AREA) ci_wheel_(&g, 0.0f, 5000.0f);
            r = ci_row_(&g, id, last, NULL);
            LNV_CHECK_NEAR(r.y + r.h, bottom.y + bottom.h - CI_B_ + (h - 150.0f), 0.05f);
        }

        LNV_CHECK_OK(lnv_node_set_length(ui, g.node, LNV_PROP_HEIGHT, lnv_length_dp(150.0f + end + CI_T_ + CI_B_ - 10.0f)));
        for (k = 0; k < 2; ++k) {
            LnvSemanticInfo info = lnv_semantic_info_init();
            if (id == LNV_WIDGET_TEXT_AREA) {
                sb_frame_(&g, 16000000LL);
                ci_wheel_(&g, 0.0f, -1.0f);
                ci_wheel_(&g, 0.0f, 5000.0f);
            }
            g.t += 16000000LL;
            pro_step_frame_(ui, 600.0f, 3000.0f, g.t);
            r = ci_row_(&g, id, 0u, NULL);
            LNV_CHECK(r.w > 0.0f);
            LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(g.node), &info));
            if (k == 0) {
                LNV_CHECK(info.scroll_v_percent > 99.0f); /* these ten DIP */
                LNV_CHECK_OK(lnv_node_set_length(ui, g.node, LNV_PROP_HEIGHT, lnv_length_dp(150.0f + end + CI_T_ + CI_B_ + 0.5f)));
            } else {
                LNV_CHECK_NEAR(info.scroll_v_percent, -1.0f, 0.0f);
            }
        }
        sb_close_(&g, id);
        if (lnv_test_current_failed() != failed) (void)printf("  in %s\n", g_ci_all_[i].name);
    }
}

/* More inset than there is view, and values that make no sense. */
static void test_insets_out_of_range(void)
{
    static const float all[][4] = {{1000.0f, 1000.0f, 1000.0f, 1000.0f}, {0.0f, 80.0f, 0.0f, 80.0f},
                                   {200.0f, 0.0f, 200.0f, 0.0f}, {1e30f, 1e30f, 1e30f, 1e30f}};
    uint32_t i, style, k;
    for (i = 0u; i < CI_COUNT_; ++i) {
        for (style = 1u; style <= 2u; ++style) {
            LnvWidgetClassId id = g_ci_all_[i].id;
            SbAll_ g;
            LnvValue v;
            LnvRect first, r;
            int failed = lnv_test_current_failed(), n;
            ci_open_(&g, id, style, false);
            first = ci_row_(&g, id, 0u, NULL);
            if (id != LNV_WIDGET_SCROLL_VIEW) LNV_CHECK_OK(lnv_node_focus(g.f.ui, g.node, LNV_FOCUS_TAB));
            for (k = 0u; k < sizeof(all) / sizeof(all[0]); ++k) {
                ci_insets_(&g, all[k][0], all[k][1], all[k][2], all[k][3]);
                for (n = 0; n < 3; ++n) {
                    ci_wheel_(&g, 10.0f, n == 1 ? -5000.0f : 5000.0f);
                    LNV_CHECK(isfinite(ci_at_(&g, id)) && ci_at_(&g, id) >= 0.0f);
                    ci_key_(&g, LNV_KEY_DOWN, 0u);
                    ci_key_(&g, LNV_KEY_PAGEDOWN, 0u);
                    ci_key_(&g, LNV_KEY_END, 0u);
                    ci_key_(&g, LNV_KEY_RIGHT, 0u);
                    ci_key_(&g, LNV_KEY_PAGEUP, 0u);
                    ci_key_(&g, LNV_KEY_HOME, 0u);
                    if (id != LNV_WIDGET_PROPERTY_GRID) sb_click_(&g, 60.0f, 60.0f); /* it would close a group */
                }
                if (id == LNV_WIDGET_LIST_VIEW && k == 2u) LNV_CHECK(ci_row_(&g, id, 0u, NULL).w >= 1.0f); /* something is left of it */
                if (k == 1u) { /* the last row still comes out from under the lower one */
                    ci_wheel_(&g, 0.0f, 5000.0f);
                    r = ci_row_(&g, id, g_ci_all_[i].rows - 1u, NULL);
                    LNV_CHECK(r.w > 0.0f && r.y + r.h <= 75.0f);
                }
            }
            ci_insets_(&g, -50.0f, -50.0f, -50.0f, -50.0f);
            ci_wheel_(&g, 0.0f, -5000.0f);
            r = ci_row_(&g, id, 0u, NULL);
            LNV_CHECK(r.x == first.x && r.y == first.y && r.w == first.w && r.h == first.h);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness(0.0f, (float)NAN, 0.0f, 0.0f);
            LNV_CHECK(lnv_node_set(g.f.ui, g.node, LNV_PROP_CONTENT_INSETS, &v) != LNV_OK);
            sb_close_(&g, id);
            if (lnv_test_current_failed() != failed) (void)printf("  in %s, style %u\n", g_ci_all_[i].name, style);
        }
    }
}

/* scroll_to_index with every alignment, in both directions of the list, and rows that are measured first. */
static void test_insets_list_scroll_to(void)
{
    uint32_t horiz, sized;
    for (horiz = 0u; horiz < 2u; ++horiz) {
        for (sized = 0u; sized < 2u; ++sized) {
            static const LnvListScrollAlign to[] = {LNV_LIST_SCROLL_START, LNV_LIST_SCROLL_CENTER, LNV_LIST_SCROLL_END,
                                                    LNV_LIST_SCROLL_NEAREST};
            SbAll_ g;
            LnvRect b;
            float lo, hi, view = horiz != 0u ? 300.0f : 150.0f;
            uint32_t k;
            int n;
            ci_open_(&g, LNV_WIDGET_LIST_VIEW, 2u, false);
            if (horiz != 0u) LNV_CHECK_OK(lnv_node_set_enum(g.f.ui, g.node, LNV_PROP_ORIENTATION, 0u));
            if (sized == 0u) LNV_CHECK_OK(lnv_node_set_float(g.f.ui, g.node, LNV_PROP_ITEM_EXTENT, 0.0f));
            ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
            b = lnv_node_window_bounds(g.f.ui, g.node);
            lo = (horiz != 0u ? b.x + CI_L_ : b.y + CI_T_) + 1.0f; /* the border */
            hi = (horiz != 0u ? b.x + view - CI_R_ : b.y + view - CI_B_) - 1.0f;
            for (k = 0u; k < 4u; ++k) {
                LnvRect r;
                float r0, r1;
                LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.f.ui, g.node, k == 3u ? 30u : 20u, to[k], false));
                for (n = 0; n < 6; ++n) sb_frame_(&g, 16000000LL);
                r = ci_row_(&g, LNV_WIDGET_LIST_VIEW, k == 3u ? 30u : 20u, NULL);
                r0 = horiz != 0u ? r.x : r.y;
                r1 = r0 + (horiz != 0u ? r.w : r.h);
                LNV_CHECK(r.w > 0.0f);
                if (k == 0u) LNV_CHECK_NEAR(r0, lo, 0.6f);
                if (k == 1u) LNV_CHECK_NEAR(0.5f * (r0 + r1), 0.5f * (lo + hi), 0.6f);
                if (k >= 2u) LNV_CHECK_NEAR(r1, hi, 0.6f);
                if (horiz != 0u) LNV_CHECK_NEAR(r.y, b.y + 1.0f + CI_T_, 0.05f);
                if (horiz != 0u) LNV_CHECK_NEAR(r.y + r.h, b.y + 149.0f - CI_B_, 0.05f);
            }
            LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.f.ui, g.node, 39u, LNV_LIST_SCROLL_START, false));
            for (n = 0; n < 6; ++n) sb_frame_(&g, 16000000LL);
            {
                LnvRect r = ci_row_(&g, LNV_WIDGET_LIST_VIEW, 39u, NULL);
                LNV_CHECK_NEAR(horiz != 0u ? r.x + r.w : r.y + r.h, hi, 0.6f);
            }
            sb_close_(&g, LNV_WIDGET_LIST_VIEW);
        }
    }
}

/* What is asked for comes out from under the insets, in both directions, and stays there when it is asked for again. */
static void test_insets_scroll_into_view(void)
{
    uint32_t style, pass;
    for (style = 1u; style <= 2u; ++style) {
        SbAll_ g;
        LnvUi *ui;
        LnvNode wide = {0}, in = {0}, box[3] = {{0}, {0}, {0}};
        LnvRect b, r;
        float bar = style == 1u ? 8.0f : 0.0f;
        int k;
        ci_open_(&g, LNV_WIDGET_SCROLL_VIEW, style, false);
        ui = g.f.ui;
        wide = lnv_node_first_child(ui, g.node);
        LNV_CHECK_OK(lnv_node_set_enum(ui, g.node, LNV_PROP_SCROLL_X, 1u));
        LNV_CHECK_OK(lnv_node_set_length(ui, wide, LNV_PROP_WIDTH, lnv_length_dp(800.0f)));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &in));
        LNV_CHECK_OK(lnv_node_set_length(ui, in, LNV_PROP_HEIGHT, lnv_length_dp(900.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, wide, in));
        for (k = 0; k < 3; ++k) { /* at the start, at the end, and between them */
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &box[k]));
            LNV_CHECK_OK(lnv_node_set_length(ui, box[k], LNV_PROP_WIDTH, lnv_length_dp(30.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, box[k], LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, box[k], LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(k == 0 ? 0.0f : (k == 1 ? 770.0f : 400.0f))));
            LNV_CHECK_OK(lnv_node_set_length(ui, box[k], LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(k == 0 ? 0.0f : (k == 1 ? 880.0f : 450.0f))));
            LNV_CHECK_OK(lnv_node_append(ui, in, box[k]));
        }
        ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
        b = lnv_node_window_bounds(ui, g.node);
        for (pass = 0u; pass < 8u; ++pass) {
            static const uint32_t order[8] = {2u, 2u, 1u, 1u, 2u, 2u, 0u, 0u};
            LNV_CHECK_OK(lnv_node_scroll_into_view(ui, box[order[pass]], false));
            sb_frame_(&g, 16000000LL);
            r = lnv_node_window_bounds(ui, box[order[pass]]);
            if (pass < 4u) {
                LNV_CHECK_NEAR(r.x + r.w, b.x + b.w - CI_R_ - bar, 0.01f);
                LNV_CHECK_NEAR(r.y + r.h, b.y + b.h - CI_B_ - bar, 0.01f);
            } else {
                LNV_CHECK_NEAR(r.x, b.x + CI_L_, 0.01f);
                LNV_CHECK_NEAR(r.y, b.y + CI_T_, 0.01f);
            }
        }
        /* Nothing is left between them: it still does not go back and forth. */
        ci_insets_(&g, 200.0f, 100.0f, 200.0f, 100.0f);
        LNV_CHECK_OK(lnv_node_scroll_into_view(ui, box[1], false));
        sb_frame_(&g, 16000000LL);
        r = lnv_node_window_bounds(ui, box[1]);
        LNV_CHECK_OK(lnv_node_scroll_into_view(ui, box[1], false));
        sb_frame_(&g, 16000000LL);
        LNV_CHECK_NEAR(lnv_node_window_bounds(ui, box[1]).y, r.y, 0.0f);
        LNV_CHECK_NEAR(lnv_node_window_bounds(ui, box[1]).x, r.x, 0.0f);
        sb_close_(&g, LNV_WIDGET_SCROLL_VIEW);
    }
}

/* Along x: the columns of a table and the lines of a text end beside the side insets as well. */
static void test_insets_sideways(void)
{
    uint32_t style, rtl;
    for (style = 1u; style <= 2u; ++style) {
        for (rtl = 0u; rtl < 2u; ++rtl) {
            SbAll_ g;
            LnvUi *ui;
            LnvRect b, r;
            LnvTextRange sel;
            float bar = style == 1u ? 8.0f : 0.0f, end;
            uint32_t n = 0u;
            ci_open_(&g, LNV_WIDGET_TABLE_VIEW, style, rtl != 0u);
            ui = g.f.ui;
            b = lnv_node_window_bounds(ui, g.node);
            ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
            LNV_CHECK_OK(lnv_node_focus(ui, g.node, LNV_FOCUS_TAB));
            ci_key_(&g, rtl != 0u ? LNV_KEY_LEFT : LNV_KEY_RIGHT, 0u); /* the second column, which is the last */
            end = scan_get_scroll_(ui, g.node).x;
            LNV_CHECK_NEAR(end, 400.0f + CI_L_ + CI_R_ + bar - 300.0f, 0.05f);
            r = lnv_node_window_bounds(ui, ci_child_(&g, "R0C2")); /* 8 DIP inside of the column */
            if (rtl != 0u) LNV_CHECK_NEAR(r.x, b.x + CI_L_ + 8.0f, 0.05f);
            else LNV_CHECK_NEAR(r.x + r.w, b.x + b.w - CI_R_ - bar - 8.0f, 0.05f);
            ci_wheel_(&g, rtl != 0u ? -500.0f : 500.0f, 0.0f);
            LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).x, end, 0.05f);
            ci_key_(&g, rtl != 0u ? LNV_KEY_RIGHT : LNV_KEY_LEFT, 0u);
            LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).x, 0.0f, 0.0f);
            sb_close_(&g, LNV_WIDGET_TABLE_VIEW);
            if (rtl != 0u) continue;

            ci_open_(&g, LNV_WIDGET_TEXT_AREA, style, false);
            ui = g.f.ui;
            LNV_CHECK_OK(lnv_node_set_bool(ui, g.node, LNV_PROP_WORD_WRAP, false));
            LNV_CHECK_OK(lnv_node_set_string(ui, g.node, LNV_PROP_TEXT,
                                             "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"));
            ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
            sel.start_byte = 80u;
            sel.end_byte = 80u;
            LNV_CHECK_OK(lnv_text_area_set_selection(ui, g.node, sel));
            LNV_CHECK_OK(lnv_node_focus(ui, g.node, LNV_FOCUS_TAB));
            ci_key_(&g, LNV_KEY_END, 0u);
            LNV_CHECK_OK(lnv_ui_semantic_text_rects(ui, lnv_semantic_id_node(g.node), 0u, 80u, &r, 1u, &n));
            LNV_CHECK_NEAR(r.x + r.w, b.x + b.w - 8.0f - CI_R_ - bar - 4.0f, 0.6f); /* the padding, room for the caret */
            ci_wheel_(&g, 5000.0f, 0.0f);
            LNV_CHECK_OK(lnv_ui_semantic_text_rects(ui, lnv_semantic_id_node(g.node), 0u, 80u, &r, 1u, &n));
            LNV_CHECK_NEAR(r.x + r.w, b.x + b.w - 8.0f - CI_R_ - bar - 4.0f, 0.6f);
            ci_key_(&g, LNV_KEY_HOME, 0u);
            LNV_CHECK_OK(lnv_ui_semantic_text_rects(ui, lnv_semantic_id_node(g.node), 0u, 80u, &r, 1u, &n));
            LNV_CHECK_NEAR(r.x, b.x + 8.0f + CI_L_, 0.05f);
            sb_close_(&g, LNV_WIDGET_TEXT_AREA);
        }
    }
}

static bool ci_render_(SbAll_ *g, unsigned char *rgba, uint32_t w, uint32_t h, uint32_t pitch)
{
    LnvGpuDevice *dev = g->f.dev;
    LnvRender2D *r2d = g->f.r2d;
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0};
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    bool ok = false;
    if (r2d == NULL) return false;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = w;
    td.height = h;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&rt, 0, sizeof(rt));
    if (lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK) {
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = tex;
        rt.content_scale = 1.0f;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(255u, 0u, 255u, 255u);
        ok = lnv_gpu_begin_frame(dev, NULL) == LNV_OK && lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK;
        if (ok) {
            LNV_CHECK_OK(lnv_ui_draw(g->f.ui, canvas));
            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));
            ok = scan_readback_rgba_(dev, tex, w, h, pitch, rgba);
        }
        lnv_gpu_texture_destroy(dev, tex);
    }
    return ok;
}

/* The largest difference of a channel. */
static int ci_diff_(const unsigned char *a, const unsigned char *b)
{
    int c, most = 0;
    for (c = 0; c < 4; ++c) {
        const int d = (int)a[c] - (int)b[c];
        if (d > most) most = d;
        if (-d > most) most = -d;
    }
    return most;
}

/* A widget with a top inset that is scrolled by as much looks exactly like one without: also what is under the inset is
 * drawn. While it is not scrolled, everything is lower by the inset; there a software renderer may round a little
 * differently. */
static void test_insets_drawn(void)
{
    const uint32_t w = 320u, h = 160u, pitch = ((320u * 4u) + 255u) & ~255u;
    unsigned char *px[3];
    uint32_t i, k, x, y;
    for (k = 0u; k < 3u; ++k) {
        px[k] = (unsigned char *)calloc((size_t)pitch, (size_t)h);
        LNV_REQUIRE(px[k] != NULL);
    }
    for (i = 1u; i < CI_COUNT_; ++i) {
        LnvWidgetClassId id = g_ci_all_[i].id;
        uint32_t head = id == LNV_WIDGET_TABLE_VIEW ? 32u : 8u, wrong = 0u, lower = 0u, marks = 0u;
        int most = 0;
        for (k = 0u; k < 3u; ++k) {
            SbAll_ g;
            bool drawn;
            g_sb_gpu_ = true;
            ci_open_(&g, id, 2u, false);
            g_sb_gpu_ = false;
            LNV_CHECK_OK(lnv_node_set_enum(g.f.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u)); /* never */
            if (id == LNV_WIDGET_TREE_VIEW) LNV_CHECK_OK(lnv_tree_view_select_node(g.f.ui, g.node, 1u, true));
            if (id == LNV_WIDGET_TABLE_VIEW) LNV_CHECK_OK(lnv_table_view_set_selected_row(g.f.ui, g.node, 0u, true));
            if (id == LNV_WIDGET_LIST_VIEW) {
                uint32_t one = 0u;
                LNV_CHECK_OK(lnv_list_view_set_selection(g.f.ui, g.node, &one, 1u));
            }
            if (k > 0u) ci_insets_(&g, 0.0f, 24.0f, 0.0f, 0.0f);
            if (k == 2u) ci_wheel_(&g, 0.0f, 24.0f);
            sb_send_(&g, LNV_EVENT_POINTER_MOVE, 590.0f, 490.0f); /* nothing is hovered */
            sb_frame_(&g, 16000000LL);
            drawn = ci_render_(&g, px[k], w, h, pitch);
            sb_close_(&g, id);
            if (!drawn) {
                printf("  SKIP: no GPU device on this machine\n");
                for (k = 0u; k < 3u; ++k) free(px[k]);
                return;
            }
        }
        for (y = 0u; y < 150u; ++y) {
            for (x = 0u; x < 300u; ++x) {
                const unsigned char *a = px[0] + (size_t)y * pitch + (size_t)x * 4u;
                if (memcmp(a, px[2] + (size_t)y * pitch + (size_t)x * 4u, 4u) != 0) wrong++;
                if (y >= head && y < 150u - 24u - 8u && x >= 6u && x < 294u) {
                    const int d = ci_diff_(a, px[1] + (size_t)(y + 24u) * pitch + (size_t)x * 4u);
                    if (d > most) most = d;
                    if (d > 2) lower++;
                    if (memcmp(a, px[0] + (size_t)y * pitch + (size_t)290u * 4u, 4u) != 0) marks++;
                }
            }
        }
        LNV_CHECK_EQ_U64(wrong, 0u);
        LNV_CHECK_EQ_U64(lower, 0u);
        LNV_CHECK(marks > 0u || id == LNV_WIDGET_LIST_VIEW); /* or nothing has been compared */
        if (wrong != 0u || lower != 0u || marks == 0u) {
            (void)printf("  in %s: %u, %u (by up to %d), %u\n", g_ci_all_[i].name, wrong, lower, most, marks);
        }
    }
    for (k = 0u; k < 3u; ++k) free(px[k]);
}

static LnvRect g_ci_caret_;

static LnvResult ci_ime_(void *user, LnvViewportId viewport, bool enabled, LnvRect caret)
{
    LNV_UNUSED(user);
    LNV_UNUSED(viewport);
    if (enabled) g_ci_caret_ = caret;
    return LNV_OK;
}

/* `a` against what is `dx` and `dy` further on in `b`. The frame of the smaller one, which is not there in the other, is
 * left out, and edges may be rounded a little differently. */
static bool ci_same_(const unsigned char *a, const unsigned char *b, uint32_t pitch, uint32_t dx, uint32_t dy, uint32_t top,
                     uint32_t *out_marks)
{
    uint32_t x, y, c, wrong = 0u;
    int most = 0;
    for (y = top; y < 126u; ++y) {
        for (x = 0u; x < 276u; ++x) {
            const unsigned char *p = a + (size_t)y * pitch + (size_t)x * 4u;
            const unsigned char *q = b + (size_t)(y + dy) * pitch + (size_t)(x + dx) * 4u;
            int off = 0;
            if (dx != 0u ? x < 2u || (x < 8u && y >= 118u) : x >= 274u || (x >= 268u && y >= 118u)) continue;
            for (c = 0u; c < 4u; ++c) {
                int d = p[c] > q[c] ? p[c] - q[c] : q[c] - p[c];
                if (d > off) off = d;
            }
            if (off > 2) wrong++;
            if (off > most) most = off;
            if (memcmp(p, a + (size_t)y * pitch + (size_t)270u * 4u, 4u) != 0) (*out_marks)++;
        }
    }
    if (wrong != 0u) (void)printf("  %u pixels differ, by up to %d of 255\n", wrong, most);
    return wrong == 0u;
}

/* With insets at the top and at one side, a widget works and looks like one that is smaller by them and has none: what is
 * hovered, selected, focused, dragged and edited, and how far a notch of the wheel and a page go. */
static void test_insets_like_a_smaller_one(void)
{
    const uint32_t w = 320u, h = 160u, pitch = ((320u * 4u) + 255u) & ~255u;
    LnvUiHostServices host;
    unsigned char *px[2];
    uint32_t i, rtl, k;
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.set_text_input_viewport = ci_ime_;
    for (k = 0u; k < 2u; ++k) {
        px[k] = (unsigned char *)calloc((size_t)pitch, (size_t)h);
        LNV_REQUIRE(px[k] != NULL);
    }
    for (i = 1u; i < CI_COUNT_; ++i) {
        for (rtl = 0u; rtl < 2u; ++rtl) {
            LnvWidgetClassId id = g_ci_all_[i].id;
            uint32_t step, dx = rtl != 0u ? 0u : 24u, top = id == LNV_WIDGET_TABLE_VIEW ? 40u : 8u;
            SbAll_ g[2];
            LnvRect caret[2] = {{0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}};
            bool drawn = true;
            int failed = lnv_test_current_failed();
            g_sb_host_ = &host;
            g_sb_gpu_ = true;
            for (k = 0u; k < 2u; ++k) {
                ci_open_(&g[k], id, 1u, rtl != 0u);
                LNV_CHECK_OK(lnv_node_set_length(g[k].f.ui, g[k].node, LNV_PROP_WIDTH, lnv_length_dp(k == 0u ? 276.0f : 300.0f)));
                LNV_CHECK_OK(lnv_node_set_length(g[k].f.ui, g[k].node, LNV_PROP_HEIGHT, lnv_length_dp(k == 0u ? 126.0f : 150.0f)));
                if (id == LNV_WIDGET_TREE_VIEW) { /* one where each row can be opened */
                    LNV_CHECK_OK(lnv_tree_view_set_model(g[k].f.ui, g[k].node, NULL));
                    g[k].tm.base.vtbl = &g_scan_open_tree_vtbl_;
                    LNV_CHECK_OK(lnv_tree_view_set_model(g[k].f.ui, g[k].node, &g[k].tm.base));
                }
                if (id == LNV_WIDGET_PROPERTY_GRID) LNV_CHECK_OK(lnv_node_set_float(g[k].f.ui, g[k].node, LNV_PROP_NAME_COLUMN_RATIO, 0.5f));
            }
            g_sb_host_ = NULL;
            g_sb_gpu_ = false;
            ci_insets_(&g[1], rtl != 0u ? 0.0f : 24.0f, 24.0f, rtl != 0u ? 24.0f : 0.0f, 0.0f);
            for (step = 0u; step < 10u && drawn; ++step) {
                uint32_t marks = 0u;
                for (k = 0u; k < 2u; ++k) {
                    LnvUi *ui = g[k].f.ui;
                    LnvRect b = lnv_node_window_bounds(ui, g[k].node);
                    /* From where the content begins. */
                    float x = b.x + (k == 0u ? 0.0f : (float)dx), y = b.y + (k == 0u ? 0.0f : 24.0f);
                    float to_x = id == LNV_WIDGET_PROPERTY_GRID ? x + 94.0f : x + 60.0f;
                    float to_y = id == LNV_WIDGET_TEXT_AREA ? y - 10.0f : y + 85.0f;
                    LnvEvent ev;
                    int f;
                    g_ci_caret_.h = 0.0f;
                    if (step >= 7u) { /* the wheel might turn an editor */
                        if (id == LNV_WIDGET_TEXT_AREA) ci_wheel_(&g[k], 0.0f, -5000.0f);
                        else scan_set_scroll_(ui, g[k].node, 0.0f, 0.0f);
                        sb_frame_(&g[k], 16000000LL);
                    }
                    switch (step) {
                    case 0u: /* as it is */ break;
                    case 1u: sb_send_(&g[k], LNV_EVENT_POINTER_MOVE, x + 60.0f, y + 85.0f); break;
                    case 2u:
                        sb_send_(&g[k], LNV_EVENT_POINTER_DOWN, x + 60.0f, y + 85.0f);
                        sb_send_(&g[k], LNV_EVENT_POINTER_UP, x + 60.0f, y + 85.0f);
                        break;
                    case 3u: ci_key_(&g[k], LNV_KEY_DOWN, 0u); break; /* the focus shows */
                    case 4u: ci_key_(&g[k], LNV_KEY_PAGEDOWN, 0u); break;
                    case 5u: /* a notch that wants to go far further than a page, back and on */
                    case 6u:
                        memset(&ev, 0, sizeof(ev));
                        ev.type = LNV_EVENT_POINTER_WHEEL;
                        ev.timestamp_ns = g[k].t;
                        ev.u.pointer.pointer_id = 1u;
                        ev.u.pointer.x = x + 60.0f;
                        ev.u.pointer.y = y + 60.0f;
                        ev.u.pointer.wheel_y = step == 5u ? 1.0f : -1.0f;
                        ev.u.pointer.wheel_unit_dip = 10000.0f;
                        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                        break;
                    case 7u: /* the split of the grid; out of the text at its top, where the inset is */
                        sb_send_(&g[k], LNV_EVENT_POINTER_MOVE, x + 134.0f, y + 85.0f);
                        sb_send_(&g[k], LNV_EVENT_POINTER_DOWN, x + 134.0f, y + 85.0f);
                        sb_send_(&g[k], LNV_EVENT_POINTER_MOVE, to_x, to_y);
                        for (f = 0; f < 3; ++f) sb_frame_(&g[k], 16000000LL);
                        sb_send_(&g[k], LNV_EVENT_POINTER_UP, to_x, to_y);
                        sb_send_(&g[k], LNV_EVENT_POINTER_MOVE, to_x + 1.0f, to_y); /* the split is still hovered */
                        break;
                    case 9u: /* the way to open a row; a name that does not fit; a text that is not there yet */
                        if (id == LNV_WIDGET_TEXT_AREA) {
                            LNV_CHECK_OK(lnv_node_set_string(ui, g[k].node, LNV_PROP_PLACEHOLDER, "xxxx"));
                            LNV_CHECK_OK(lnv_node_set_string(ui, g[k].node, LNV_PROP_TEXT, ""));
                        } else if (id == LNV_WIDGET_PROPERTY_GRID) {
                            LNV_CHECK_OK(lnv_node_set_float(ui, g[k].node, LNV_PROP_NAME_COLUMN_RATIO, 0.15f));
                            sb_send_(&g[k], LNV_EVENT_POINTER_MOVE, x + (rtl != 0u ? 250.0f : 15.0f), y + 100.0f);
                        } else {
                            float open_x = x + (rtl != 0u ? 276.0f - 8.0f - 13.0f : 13.0f);
                            sb_send_(&g[k], LNV_EVENT_POINTER_DOWN, open_x, y + 85.0f);
                            sb_send_(&g[k], LNV_EVENT_POINTER_UP, open_x, y + 85.0f);
                        }
                        break;
                    default: /* the value of a property: its editor opens */
                        if (id == LNV_WIDGET_PROPERTY_GRID) { /* so that the second one is in view, a number */
                            scan_set_scroll_(ui, g[k].node, 0.0f, 70.0f);
                            sb_frame_(&g[k], 16000000LL);
                        }
                        sb_send_(&g[k], LNV_EVENT_POINTER_DOWN, x + (rtl != 0u ? 40.0f : 220.0f), y + 85.0f);
                        sb_send_(&g[k], LNV_EVENT_POINTER_UP, x + (rtl != 0u ? 40.0f : 220.0f), y + 85.0f);
                        break;
                    }
                    for (f = 0; f < 3; ++f) sb_frame_(&g[k], 16000000LL);
                    if (g_ci_caret_.h > 0.0f) { /* the input method has been told where the caret is */
                        caret[k] = lnv_rect(g_ci_caret_.x - x, g_ci_caret_.y - y, g_ci_caret_.w, g_ci_caret_.h);
                    }
                    if (step == 7u && id == LNV_WIDGET_PROPERTY_GRID) { /* or nothing has been dragged */
                        LnvValue ratio;
                        LNV_CHECK_OK(lnv_node_get(ui, g[k].node, LNV_PROP_NAME_COLUMN_RATIO, &ratio));
                        LNV_CHECK_NEAR(ratio.u.f, rtl != 0u ? 174.0f / 268.0f : 94.0f / 268.0f, 0.001f);
                    }
                    if (step == 9u && id == LNV_WIDGET_PROPERTY_GRID) {
                        bool cut = false;
                        LNV_CHECK(lnv_wpg_hover_tip_for_test_(ui, g[k].node, NULL, &cut, NULL, NULL) && cut);
                    }
                    if (step == 8u && id == LNV_WIDGET_PROPERTY_GRID) {
                        LNV_CHECK(lnv_wpg_active_editor_for_test_(ui, g[k].node, NULL, NULL));
                    }
                    drawn = ci_render_(&g[k], px[k], w, h, pitch) && drawn;
                }
                if (id == LNV_WIDGET_TEXT_AREA && step >= 2u) {
                    LNV_CHECK(caret[0].h > 0.0f);
                    LNV_CHECK_NEAR(caret[0].x, caret[1].x, 0.01f);
                    LNV_CHECK_NEAR(caret[0].y, caret[1].y, 0.01f);
                }
                if (drawn) {
                    bool same = ci_same_(px[0], px[1], pitch, dx, 24u, top, &marks);
                    LNV_CHECK(same && marks > 0u);
                    if (!same || marks == 0u) (void)printf("  after step %u\n", step);
                }
            }
            if (!drawn) (void)printf("  SKIP: no GPU device on this machine\n");
            for (k = 0u; k < 2u; ++k) sb_close_(&g[k], id);
            if (lnv_test_current_failed() != failed) (void)printf("  in %s, %s\n", g_ci_all_[i].name, rtl != 0u ? "right to left" : "left to right");
        }
    }
    for (k = 0u; k < 2u; ++k) free(px[k]);
}

/* What does not need more than one frame: the hint of an empty text, natural sizes, what a screen reader is told is in view,
 * and the wheel where nothing is left between the insets. */
static void test_insets_details(void)
{
    uint32_t i, k;
    for (i = 0u; i < CI_COUNT_; ++i) {
        LnvWidgetClassId id = g_ci_all_[i].id;
        LnvVec2 size[2];
        SbAll_ g;
        int failed = lnv_test_current_failed();
        for (k = 0u; k < 2u; ++k) { /* as high and as wide as it wants to be */
            LnvNode outer = {0};
            LnvUi *ui;
            LnvRect b;
            ci_open_(&g, id, 1u, false);
            ui = g.f.ui;
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &outer));
            LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
            LNV_CHECK_OK(lnv_node_set_enum(ui, outer, LNV_PROP_SCROLL_X, 1u));
            LNV_CHECK_OK(lnv_node_detach(ui, g.node));
            LNV_CHECK_OK(lnv_node_append(ui, outer, g.node));
            LNV_CHECK_OK(lnv_node_append(ui, g.f.root, outer));
            LNV_CHECK_OK(lnv_node_set_length(ui, g.node, LNV_PROP_WIDTH, lnv_length(0.0f, LNV_UNIT_AUTO)));
            LNV_CHECK_OK(lnv_node_set_length(ui, g.node, LNV_PROP_HEIGHT, lnv_length(0.0f, LNV_UNIT_AUTO)));
            if (id == LNV_WIDGET_LIST_VIEW) LNV_CHECK_OK(lnv_node_set_float(ui, g.node, LNV_PROP_ITEM_EXTENT, 4.0f));
            if (id == LNV_WIDGET_TREE_VIEW || id == LNV_WIDGET_TABLE_VIEW) { /* none of them is higher than it likes to be */
                LNV_CHECK_OK(lnv_node_set_float(ui, g.node, id == LNV_WIDGET_TABLE_VIEW ? LNV_PROP_ROW_HEIGHT : LNV_PROP_ITEM_EXTENT, 8.0f));
            }
            if (id == LNV_WIDGET_PROPERTY_GRID) LNV_CHECK_OK(lnv_node_set_float(ui, g.node, LNV_PROP_ROW_HEIGHT, 16.0f));
            if (id == LNV_WIDGET_SCROLL_VIEW) {
                LNV_CHECK_OK(lnv_node_set_length(ui, lnv_node_first_child(ui, g.node), LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
            }
            ci_insets_(&g, k == 0u ? 0.0f : CI_L_, k == 0u ? 0.0f : CI_T_, k == 0u ? 0.0f : CI_R_, k == 0u ? 0.0f : CI_B_);
            b = lnv_node_window_bounds(ui, g.node);
            size[k] = lnv_vec2(b.w, b.h);
            sb_close_(&g, id);
        }
        LNV_CHECK_NEAR(size[1].x - size[0].x, CI_L_ + CI_R_, 0.01f);
        LNV_CHECK_NEAR(size[1].y - size[0].y, CI_T_ + CI_B_, 0.01f);

        /* Nothing is left between the insets: a notch still goes no further than a page of what there is. */
        ci_open_(&g, id, 2u, false);
        ci_insets_(&g, 0.0f, 100.0f, 0.0f, 100.0f);
        {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_WHEEL;
            ev.timestamp_ns = g.t;
            ev.u.pointer.x = 50.0f;
            ev.u.pointer.y = 60.0f;
            ev.u.pointer.wheel_y = -1.0f;
            ev.u.pointer.wheel_unit_dip = 10000.0f;
            LNV_CHECK_OK(lnv_ui_push_event(g.f.ui, &ev));
            sb_frame_(&g, 16000000LL);
            sb_frame_(&g, 16000000LL);
            LNV_CHECK(ci_at_(&g, id) > 50.0f && ci_at_(&g, id) <= 0.9f * 150.0f + 0.01f);
        }
        if (id == LNV_WIDGET_SCROLL_VIEW || id == LNV_WIDGET_LIST_VIEW) { /* there is nothing to bring out from behind them */
            LnvSemanticInfo info = lnv_semantic_info_init();
            if (id == LNV_WIDGET_LIST_VIEW) LNV_CHECK_OK(lnv_list_view_set_model(g.f.ui, g.node, NULL));
            else LNV_CHECK_OK(lnv_node_detach(g.f.ui, lnv_node_first_child(g.f.ui, g.node)));
            sb_frame_(&g, 16000000LL);
            LNV_CHECK_OK(lnv_ui_semantic_info(g.f.ui, lnv_semantic_id_node(g.node), &info));
            LNV_CHECK_NEAR(info.scroll_v_percent, -1.0f, 0.0f);
            if (id == LNV_WIDGET_SCROLL_VIEW) {
                LnvNode flat = {0};
                LNV_CHECK_OK(lnv_node_create(g.f.ui, LNV_WIDGET_COLUMN, &flat));
                LNV_CHECK_OK(lnv_node_append(g.f.ui, g.node, flat));
                sb_frame_(&g, 16000000LL);
                LNV_CHECK_OK(lnv_ui_semantic_info(g.f.ui, lnv_semantic_id_node(g.node), &info));
                LNV_CHECK_NEAR(info.scroll_v_percent, -1.0f, 0.0f);
            }
        }
        sb_close_(&g, id);

        if (id == LNV_WIDGET_TABLE_VIEW) { /* cells are on both sides of a bar that is beside an inset */
            LnvRect b;
            ci_open_(&g, id, 1u, false);
            ci_insets_(&g, 0.0f, 0.0f, 40.0f, 0.0f);
            b = lnv_node_window_bounds(g.f.ui, g.node);
            LNV_CHECK_EQ_U64(lnv_ui_hit_test(g.f.ui, lnv_vec2(b.x + b.w - 3.0f, b.y + 46.0f)).id, ci_child_(&g, "R0C2").id);
            LNV_CHECK_EQ_U64(lnv_ui_hit_test(g.f.ui, lnv_vec2(b.x + b.w - 50.0f, b.y + 46.0f)).id, ci_child_(&g, "R0C2").id);
            sb_close_(&g, id);
        }

        /* The rows behind both insets are among those in view. */
        if (id == LNV_WIDGET_TREE_VIEW || id == LNV_WIDGET_TABLE_VIEW || id == LNV_WIDGET_PROPERTY_GRID) {
            LnvSemanticId kids[64];
            uint32_t n, seen = 0u;
            LnvRect b, first;
            ci_open_(&g, id, 2u, false);
            first = ci_row_(&g, id, 0u, NULL);
            ci_insets_(&g, CI_L_, CI_T_, CI_R_, CI_B_);
            ci_wheel_(&g, 0.0f, 60.0f);
            b = lnv_node_window_bounds(g.f.ui, g.node);
            n = lnv_ui_semantic_children_ex(g.f.ui, lnv_semantic_id_node(g.node), kids, 64u);
            for (k = 0u; k < n && k < 64u; ++k) {
                LnvSemanticInfo info = lnv_semantic_info_init();
                if (kids[k].sub_id == 0u) continue;
                LNV_CHECK_OK(lnv_ui_semantic_info(g.f.ui, kids[k], &info));
                if (info.bounds_dip.h < first.h - 1.0f) continue;
                if (info.bounds_dip.y <= first.y + 1.0f && info.bounds_dip.y + info.bounds_dip.h > first.y + 1.0f) seen |= 1u;
                if (info.bounds_dip.y < b.y + b.h - 3.0f && info.bounds_dip.y + info.bounds_dip.h >= b.y + b.h - 3.0f) seen |= 2u;
            }
            LNV_CHECK_EQ_U64(seen, 3u);
            sb_close_(&g, id);
        }
        if (lnv_test_current_failed() != failed) (void)printf("  in %s\n", g_ci_all_[i].name);
    }
}

/* Text is wrapped to what the side insets leave, and lines that turn out to be higher than expected do not get out of
 * place while they are drawn for the first time. */
static void test_insets_wrapped_text(void)
{
    const uint32_t w = 320u, h = 160u, pitch = ((320u * 4u) + 255u) & ~255u;
    float high[2];
    uint32_t k;
    unsigned char *px[2];
    SbAll_ g;
    char text[2000];
    size_t i;
    for (k = 0u; k < 2u; ++k) {
        LnvNode outer = {0}, t = {0};
        g_sb_gpu_ = true; /* with a font */
        ci_open_(&g, LNV_WIDGET_SCROLL_VIEW, 2u, false);
        g_sb_gpu_ = false;
        LNV_CHECK_OK(lnv_node_create(g.f.ui, LNV_WIDGET_SCROLL_VIEW, &outer));
        LNV_CHECK_OK(lnv_node_set_length(g.f.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_detach(g.f.ui, g.node));
        LNV_CHECK_OK(lnv_node_append(g.f.ui, outer, g.node));
        LNV_CHECK_OK(lnv_node_append(g.f.ui, g.f.root, outer));
        LNV_CHECK_OK(lnv_node_set_length(g.f.ui, g.node, LNV_PROP_WIDTH, lnv_length_dp(k == 0u ? 150.0f : 150.0f + CI_L_ + CI_R_)));
        LNV_CHECK_OK(lnv_node_set_length(g.f.ui, g.node, LNV_PROP_HEIGHT, lnv_length(0.0f, LNV_UNIT_AUTO)));
        LNV_CHECK_OK(lnv_node_detach(g.f.ui, lnv_node_first_child(g.f.ui, g.node)));
        LNV_CHECK_OK(lnv_node_create(g.f.ui, LNV_WIDGET_TEXT, &t));
        LNV_CHECK_OK(lnv_node_set_string(g.f.ui, t, LNV_PROP_TEXT, "xxxx xxxx xxxx xxxx xxxx xxxx xxxx xxxx xxxx xxxx xxxx xxxx"));
        LNV_CHECK_OK(lnv_node_append(g.f.ui, g.node, t));
        ci_insets_(&g, k == 0u ? 0.0f : CI_L_, k == 0u ? 0.0f : CI_T_, k == 0u ? 0.0f : CI_R_, k == 0u ? 0.0f : CI_B_);
        high[k] = lnv_node_window_bounds(g.f.ui, g.node).h;
        LNV_CHECK(high[0] > 30.0f);
        sb_close_(&g, LNV_WIDGET_SCROLL_VIEW);
    }
    LNV_CHECK_NEAR(high[1] - high[0], CI_T_ + CI_B_, 0.01f);

    for (i = 0u; i + 1u < sizeof(text); ++i) text[i] = i % 100u == 99u ? '\n' : (i % 5u == 4u ? ' ' : 'x');
    text[i] = '\0';
    for (k = 0u; k < 2u; ++k) {
        px[k] = (unsigned char *)calloc((size_t)pitch, (size_t)h);
        LNV_REQUIRE(px[k] != NULL);
    }
    g_sb_gpu_ = true;
    ci_open_(&g, LNV_WIDGET_TEXT_AREA, 2u, false);
    g_sb_gpu_ = false;
    LNV_CHECK_OK(lnv_node_set_enum(g.f.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_set_string(g.f.ui, g.node, LNV_PROP_TEXT, text));
    ci_insets_(&g, 0.0f, 24.0f, 0.0f, 0.0f);
    ci_wheel_(&g, 0.0f, 5000.0f);
    for (i = 0u; i < 12u; ++i) {
        ci_wheel_(&g, 0.0f, -37.0f);
        if (!ci_render_(&g, px[0], w, h, pitch)) {
            (void)printf("  SKIP: no GPU device on this machine\n");
            break;
        }
        LNV_CHECK(ci_render_(&g, px[1], w, h, pitch));
        LNV_CHECK(memcmp(px[0], px[1], (size_t)pitch * h) == 0); /* nothing has happened in between */
    }
    sb_close_(&g, LNV_WIDGET_TEXT_AREA);
    for (k = 0u; k < 2u; ++k) free(px[k]);
}


static void ci_reveal_(SbAll_ *g, LnvWidgetClassId widget, uint32_t row, LnvNode box)
{
    LnvUi *ui = g->f.ui;
    if (widget == LNV_WIDGET_SCROLL_VIEW) {
        LNV_CHECK_OK(lnv_node_scroll_into_view(ui, box, false));
    } else if (widget == LNV_WIDGET_LIST_VIEW) {
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, g->node, row, LNV_LIST_SCROLL_NEAREST, false));
    } else if (widget == LNV_WIDGET_TABLE_VIEW) {
        LNV_CHECK_OK(lnv_node_focus(ui, g->node, LNV_FOCUS_TAB)); /* only the keyboard asks for a row */
        LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, g->node, row - 1u, true));
        ci_key_(g, LNV_KEY_DOWN, 0u);
    } else {
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_virtual(g->node, row + 1u), LNV_SEM_ACTION_SCROLL_INTO_VIEW,
                                               NULL));
    }
    sb_frame_(g, 16000000LL);
}

/* A row that is higher than the view cannot be in view as a whole. Asked for it, the view goes to the nearer end of it, and
 * stays there when it is asked again; if there is nothing but this row in view already, it does not move at all. That does
 * not depend on insets. */
static void test_insets_row_higher_than_the_view(void)
{
    uint32_t i, with;
    for (i = 0u; i < CI_COUNT_; ++i) {
        for (with = 0u; with < 2u; ++with) {
            LnvWidgetClassId id = g_ci_all_[i].id;
            float top = with != 0u ? CI_T_ : 0.0f, bottom = with != 0u ? CI_B_ : 0.0f, start, at, h;
            SbAll_ g;
            LnvUi *ui;
            LnvNode box = {0};
            LnvRect b, r;
            LnvPropId prop = id == LNV_WIDGET_LIST_VIEW || id == LNV_WIDGET_TREE_VIEW ? LNV_PROP_ITEM_EXTENT : LNV_PROP_ROW_HEIGHT;
            int failed = lnv_test_current_failed(), k;
            ci_open_(&g, id, 2u, false);
            ui = g.f.ui;
            if (id == LNV_WIDGET_TEXT_AREA) { /* its rows are lines, and what is asked for is the caret */
                if (with != 0u) ci_insets_(&g, 0.0f, 100.0f, 0.0f, 100.0f);
                else LNV_CHECK_OK(lnv_node_set_length(ui, g.node, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
                LNV_CHECK_OK(lnv_node_focus(ui, g.node, LNV_FOCUS_TAB));
                for (k = 0; k < 6; ++k) ci_key_(&g, LNV_KEY_DOWN, 0u);
                ci_key_(&g, LNV_KEY_RIGHT, 0u);
                at = ci_at_(&g, id);
                LNV_CHECK(at > 0.0f);
                for (k = 0; k < 4; ++k) {
                    ci_key_(&g, k % 2 == 0 ? LNV_KEY_RIGHT : LNV_KEY_LEFT, 0u);
                    LNV_CHECK_NEAR(ci_at_(&g, id), at, 0.0f);
                }
                sb_close_(&g, id);
                if (lnv_test_current_failed() != failed) (void)printf("  in %s, %s insets\n", g_ci_all_[i].name, with != 0u ? "with" : "without");
                continue;
            }
            if (id == LNV_WIDGET_SCROLL_VIEW) {
                LnvNode column = lnv_node_first_child(ui, g.node);
                LNV_CHECK_OK(lnv_node_set_length(ui, column, LNV_PROP_HEIGHT, lnv_length_dp(2000.0f)));
                for (k = 0; k < 5; ++k) {
                    LnvNode c = {0};
                    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &c));
                    LNV_CHECK_OK(lnv_node_set_length(ui, c, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));
                    LNV_CHECK_OK(lnv_node_append(ui, column, c));
                    if (k == 3) box = c;
                }
            } else {
                LNV_CHECK_OK(lnv_node_set_float(ui, g.node, prop, 400.0f));
            }
            ci_insets_(&g, 0.0f, top, 0.0f, bottom);
            b = lnv_node_window_bounds(ui, g.node);
            r = id == LNV_WIDGET_SCROLL_VIEW ? lnv_node_window_bounds(ui, box) : ci_row_(&g, id, 0u, NULL);
            h = r.h;
            LNV_CHECK(h > 150.0f);
            start = 3.0f * h;

            for (k = 0; k < 3; ++k) { /* from before it: its start */
                ci_reveal_(&g, id, 3u, box);
                LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).y, start, 0.05f);
            }
            scan_set_scroll_(ui, g.node, 0.0f, start + 50.0f);
            sb_frame_(&g, 16000000LL);
            for (k = 0; k < 2; ++k) { /* there is nothing else in view */
                ci_reveal_(&g, id, 3u, box);
                LNV_CHECK_NEAR(scan_get_scroll_(ui, g.node).y, start + 50.0f, 0.05f);
            }
            ci_wheel_(&g, 0.0f, 5000.0f);
            for (k = 0; k < 3; ++k) { /* from behind it: its end */
                ci_reveal_(&g, id, 3u, box);
                r = id == LNV_WIDGET_SCROLL_VIEW ? lnv_node_window_bounds(ui, box) : ci_row_(&g, id, 3u, NULL);
                LNV_CHECK_NEAR(r.y + r.h, b.y + b.h - bottom, 1.05f); /* there may be a border */
            }
            sb_close_(&g, id);
            if (lnv_test_current_failed() != failed) (void)printf("  in %s, %s insets\n", g_ci_all_[i].name, with != 0u ? "with" : "without");
        }
    }
}

/* ---- KI-319: TreeView & TableView bind only on enter, identity/data/state/column/expand changes ---- */

typedef struct Ki319TreeModel_ {
    LnvTreeModel base;
    uint32_t root_count;
    uint32_t ver[64];
    LnvTreeModelChangedFn cb;
    void *cb_user;
    uint64_t leaf_id; /* this one has lost its children; 0 = none */
} Ki319TreeModel_;

static uint32_t ki319_tm_child_count_(const LnvTreeModel *m, uint64_t parent_id)
{
    const Ki319TreeModel_ *tm = (const Ki319TreeModel_ *)m;
    if (parent_id == LNV_TREE_ROOT_ID) return tm->root_count;
    if (parent_id == tm->leaf_id) return 0u;
    if (parent_id >= 1ull && parent_id <= (uint64_t)tm->root_count) return 2u;
    return 0u;
}
static uint64_t ki319_tm_child_id_(const LnvTreeModel *m, uint64_t parent_id, uint32_t idx)
{
    const Ki319TreeModel_ *tm = (const Ki319TreeModel_ *)m;
    if (parent_id == LNV_TREE_ROOT_ID && idx < tm->root_count) return (uint64_t)(idx + 1u);
    if (parent_id >= 1ull && parent_id <= (uint64_t)tm->root_count && idx < 2u) {
        return 1000ull + parent_id * 10ull + (uint64_t)idx;
    }
    return 0ull;
}
static bool ki319_tm_has_children_(const LnvTreeModel *m, uint64_t node_id)
{
    const Ki319TreeModel_ *tm = (const Ki319TreeModel_ *)m;
    return node_id >= 1ull && node_id <= (uint64_t)tm->root_count && node_id != tm->leaf_id;
}
static uint32_t ki319_tm_view_type_(const LnvTreeModel *m, uint64_t node_id)
{
    LNV_UNUSED(m);
    LNV_UNUSED(node_id);
    return 0u;
}
static LnvResult ki319_tm_sub_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Ki319TreeModel_ *tm = (Ki319TreeModel_ *)m;
    tm->cb = fn;
    tm->cb_user = user;
    *out_tok = 1ull;
    return LNV_OK;
}
static void ki319_tm_unsub_(LnvTreeModel *m, uint64_t tok)
{
    Ki319TreeModel_ *tm = (Ki319TreeModel_ *)m;
    LNV_UNUSED(tok);
    tm->cb = NULL;
    tm->cb_user = NULL;
}
static const LnvTreeModelVtbl g_ki319_tm_vtbl_ = {
    sizeof(LnvTreeModelVtbl), ki319_tm_child_count_, ki319_tm_child_id_, ki319_tm_has_children_,
    ki319_tm_view_type_, ki319_tm_sub_, ki319_tm_unsub_
};

typedef struct Ki319TreeDel_ {
    LnvNode tree;
    uint32_t bind_calls;
    uint64_t last_ids[256];
    uint32_t last_id_count;
    bool last_sel_seen;
    bool last_exp_seen;
    bool last_kids_seen;
    uint32_t last_depth_seen;
} Ki319TreeDel_;

static LnvResult ki319_td_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    LNV_UNUSED(vt);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void ki319_td_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *model, uint64_t nid,
                           uint32_t depth, bool expanded, bool has_children, void *user)
{
    const Ki319TreeModel_ *tm = (const Ki319TreeModel_ *)model;
    Ki319TreeDel_ *d = (Ki319TreeDel_ *)user;
    uint64_t sel_ids[8];
    uint32_t sel_tot = 0u, k, ver = (nid < 64ull) ? tm->ver[nid] : 0u;
    bool is_sel = false;
    char buf[96];
    d->last_kids_seen = has_children;
    d->bind_calls++;
    if (d->last_id_count < 256u) d->last_ids[d->last_id_count++] = nid;
    if (lnv_tree_view_get_selected(ui, d->tree, sel_ids, 8u, &sel_tot) == LNV_OK) {
        for (k = 0u; k < sel_tot && k < 8u; ++k) {
            if (sel_ids[k] == nid) is_sel = true;
        }
    }
    d->last_sel_seen = is_sel;
    d->last_exp_seen = expanded;
    d->last_depth_seen = depth;
    snprintf(buf, sizeof(buf), "n%llu:v%u:d%u:e%d:s%d", (unsigned long long)nid, (unsigned)ver,
             (unsigned)depth, expanded ? 1 : 0, is_sel ? 1 : 0);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

static bool ki319_tree_has_text_(LnvUi *ui, LnvNode tree, const char *needle)
{
    LnvNode ch = lnv_node_first_child(ui, tree);
    while (ch.id != 0u) {
        const char *t = lnv_node_get_string(ui, ch, LNV_PROP_TEXT, NULL);
        if (t != NULL && strstr(t, needle) != NULL) return true;
        ch = lnv_node_next_sibling(ui, ch);
    }
    return false;
}

static void test_pro_ki319_tree_bind_cache(void)
{
    ProFx_ f;
    LnvNode tv = {0};
    Ki319TreeModel_ tm;
    Ki319TreeDel_ td;
    LnvTreeViewDelegate del;
    int64_t tns = 1000000LL;
    uint32_t init_binds, scroll_binds, frame_i, scroll_frames = 0u;
    int64_t a0, a1;
    LnvEvent ev;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&tm, 0, sizeof(tm));
    tm.base.vtbl = &g_ki319_tm_vtbl_;
    tm.root_count = 30u;
    memset(&td, 0, sizeof(td));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(224.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tv));
    td.tree = tv;
    del = lnv_tree_view_delegate_default();
    del.create_item = ki319_td_create_;
    del.bind_item = ki319_td_bind_;
    del.user = &td;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));

    pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
    init_binds = td.bind_calls;
    LNV_CHECK(init_binds > 0u && init_binds <= 12u);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n1:v0:d0:e0:s0"));

    /* Idle re-arrange / redraw must NOT rebind anything. */
    td.bind_calls = 0u;
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 28.0f));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(td.bind_calls, 0u);

    /* One wheel notch with smooth scrolling across frames: bind ONLY newly appearing rows. */
    td.bind_calls = 0u;
    td.last_id_count = 0u;
    a0 = f.stats.total_allocs;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = tns;
    ev.u.pointer.x = 120.0f;
    ev.u.pointer.y = 100.0f;
    ev.u.pointer.wheel_y = -1.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    for (frame_i = 0u; frame_i < 24u; ++frame_i) {
        tns += 16000000LL;
        pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
        scroll_frames++;
    }
    a1 = f.stats.total_allocs;
    scroll_binds = td.bind_calls;
    printf("KI319_TREE_SCROLL_STATS binds=%u allocs=%lld frames=%u\n",
           (unsigned)scroll_binds, (long long)(a1 - a0), (unsigned)scroll_frames);
    LNV_CHECK(scroll_binds <= 6u);

    /* Model updates 1 visible node -> bind ONLY that 1 node. */
    td.bind_calls = 0u;
    td.last_id_count = 0u;
    tm.ver[5] = 42u;
    if (tm.cb != NULL) {
        LnvTreeChange ch;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_TREE_CHANGE_NODE_UPDATE;
        ch.parent_id = 5ull;
        tm.cb(tm.cb_user, &ch);
    }
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(td.bind_calls, 1u);
    LNV_CHECK_EQ_U64(td.last_ids[0], 5ull);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n5:v42:"));

    /* Selection change between two visible nodes -> bind ONLY those 2 nodes. */
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 5ull, true));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n5:v42:d0:e0:s1"));
    td.bind_calls = 0u;
    td.last_id_count = 0u;
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 6ull, true));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(td.bind_calls, 2u);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n5:v42:d0:e0:s0"));
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n6:v0:d0:e0:s1"));

    /* Expand & collapse a visible parent node -> expanded flag & child depth update properly. */
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, tv, 5ull));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n5:v42:d0:e1:s0"));
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n1050:v0:d1:e0:s0"));
    LNV_CHECK_OK(lnv_tree_view_collapse(f.ui, tv, 5ull));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n5:v42:d0:e0:s0"));
    LNV_CHECK(!ki319_tree_has_text_(f.ui, tv, "n1050:"));

    /* A folder turns out to be empty, and has something in it later on: an update of that node alone says so. */
    {
        int k;
        for (k = 0; k < 2; ++k) {
            LnvTreeChange ch;
            memset(&ch, 0, sizeof(ch));
            tm.leaf_id = k == 0 ? 5ull : 0ull;
            td.bind_calls = 0u;
            td.last_id_count = 0u;
            ch.kind = LNV_TREE_CHANGE_NODE_UPDATE;
            ch.parent_id = 5ull;
            LNV_REQUIRE(tm.cb != NULL);
            tm.cb(tm.cb_user, &ch);
            pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
            LNV_CHECK_EQ_U64(td.bind_calls, 1u);
            LNV_CHECK_EQ_U64(td.last_ids[0], 5ull);
            LNV_CHECK(td.last_kids_seen == (k == 1));
        }
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Ki319ListModel_ {
    LnvListModel base;
    uint32_t count;
    uint32_t keys[64];
    uint32_t vals[64];
    LnvListModelChangedFn cb;
    void *cb_user;
} Ki319ListModel_;

static uint32_t ki319_lm_count_(const LnvListModel *m) { return ((const Ki319ListModel_ *)m)->count; }
static uint64_t ki319_lm_key_(const LnvListModel *m, uint32_t idx)
{
    const Ki319ListModel_ *lm = (const Ki319ListModel_ *)m;
    return idx < lm->count ? (uint64_t)lm->keys[idx] : 0ull;
}
static uint32_t ki319_lm_idx_of_key_(const LnvListModel *m, uint64_t key)
{
    const Ki319ListModel_ *lm = (const Ki319ListModel_ *)m;
    uint32_t i;
    for (i = 0u; i < lm->count; ++i) {
        if ((uint64_t)lm->keys[i] == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}
static uint32_t ki319_lm_vt_(const LnvListModel *m, uint32_t idx)
{
    LNV_UNUSED(m);
    LNV_UNUSED(idx);
    return 0u;
}
static LnvResult ki319_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Ki319ListModel_ *lm = (Ki319ListModel_ *)m;
    lm->cb = fn;
    lm->cb_user = user;
    *out_tok = 1ull;
    return LNV_OK;
}
static void ki319_lm_unsub_(LnvListModel *m, uint64_t tok)
{
    Ki319ListModel_ *lm = (Ki319ListModel_ *)m;
    LNV_UNUSED(tok);
    lm->cb = NULL;
    lm->cb_user = NULL;
}
static const LnvListModelVtbl g_ki319_lm_vtbl_ = {
    sizeof(LnvListModelVtbl), ki319_lm_count_, ki319_lm_key_, ki319_lm_vt_,
    ki319_lm_idx_of_key_, ki319_lm_sub_, ki319_lm_unsub_
};

typedef struct Ki319TableDel_ {
    LnvNode tbl;
    uint32_t bind_calls;
} Ki319TableDel_;

static LnvResult ki319_cd_create_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out)
{
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void ki319_cd_bind_(LnvUi *ui, LnvNode cell, const LnvListModel *model, uint32_t row,
                           uint32_t col_id, void *user)
{
    const Ki319ListModel_ *lm = (const Ki319ListModel_ *)model;
    Ki319TableDel_ *d = (Ki319TableDel_ *)user;
    uint32_t sel_rows[8];
    uint32_t sel_tot = 0u, k;
    bool is_sel = false;
    char buf[96];
    d->bind_calls++;
    if (lnv_table_view_get_selected_rows(ui, d->tbl, sel_rows, 8u, &sel_tot) == LNV_OK) {
        for (k = 0u; k < sel_tot && k < 8u; ++k) {
            if (sel_rows[k] == row) is_sel = true;
        }
    }
    snprintf(buf, sizeof(buf), "r%u:c%u:k%u:v%u:s%d", (unsigned)row, (unsigned)col_id,
             (unsigned)(row < lm->count ? lm->keys[row] : 0u),
             (unsigned)(row < lm->count ? lm->vals[row] : 0u), is_sel ? 1 : 0);
    (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, buf);
}

static void test_pro_ki319_table_bind_cache(void)
{
    ProFx_ f;
    LnvNode tbl = {0};
    Ki319ListModel_ lm;
    Ki319TableDel_ cd;
    LnvTableCellDelegate del;
    LnvTableColumnDesc cols[3];
    LnvTableColumnState cstates[3];
    int64_t tns = 1000000LL;
    uint32_t i, init_binds, scroll_binds, frame_i, scroll_frames = 0u;
    int64_t a0, a1;
    LnvEvent ev;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_ki319_lm_vtbl_;
    lm.count = 40u;
    for (i = 0u; i < 40u; ++i) {
        lm.keys[i] = i + 1u;
        lm.vals[i] = (i + 1u) * 10u;
    }
    memset(&cd, 0, sizeof(cd));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length_dp(254.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_HEADER_HEIGHT, 30.0f));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tbl));
    for (i = 0u; i < 3u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = (i == 0u) ? "A" : (i == 1u ? "B" : "C");
        cols[i].width_dip = 100.0f;
    }
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, cols, 3u));
    cd.tbl = tbl;
    del = lnv_table_cell_delegate_default();
    del.create_cell = ki319_cd_create_;
    del.bind_cell = ki319_cd_bind_;
    del.user = &cd;
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &del));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));

    pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
    init_binds = cd.bind_calls;
    LNV_CHECK(init_binds > 0u && init_binds <= 36u);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r0:c1:k1:v10:s0"));

    /* Idle re-arrange / redraw must NOT rebind anything. */
    cd.bind_calls = 0u;
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(cd.bind_calls, 0u);

    /* Smooth scroll one wheel notch: bind ONLY newly appearing rows * 3 cols. */
    cd.bind_calls = 0u;
    a0 = f.stats.total_allocs;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = tns;
    ev.u.pointer.x = 120.0f;
    ev.u.pointer.y = 120.0f;
    ev.u.pointer.wheel_y = -1.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    for (frame_i = 0u; frame_i < 24u; ++frame_i) {
        tns += 16000000LL;
        pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
        scroll_frames++;
    }
    a1 = f.stats.total_allocs;
    scroll_binds = cd.bind_calls;
    printf("KI319_TABLE_SCROLL_STATS binds=%u allocs=%lld frames=%u\n",
           (unsigned)scroll_binds, (long long)(a1 - a0), (unsigned)scroll_frames);
    LNV_CHECK(scroll_binds <= 18u);

    /* Model updates 1 visible row -> bind ONLY that 1 row (3 cells). */
    cd.bind_calls = 0u;
    lm.vals[5] = 999u;
    if (lm.cb != NULL) {
        LnvListChange ch;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_UPDATE;
        ch.index = 5u;
        ch.count = 1u;
        lm.cb(lm.cb_user, &ch);
    }
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(cd.bind_calls, 3u);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r5:c1:k6:v999:s0"));

    /* Selection change between two visible rows -> bind ONLY those 2 rows (6 cells). */
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, 5u, true));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r5:c1:k6:v999:s1"));
    cd.bind_calls = 0u;
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, 6u, true));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(cd.bind_calls, 6u);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r5:c1:k6:v999:s0"));
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r6:c1:k7:v70:s1"));

    /* Column change (hide col 2, reorder col 3 before col 1) -> visible cells updated. */
    cstates[0] = lnv_table_column_state_default();
    cstates[0].column_id = 3u; cstates[0].width_dip = 100.0f; cstates[0].hidden = false;
    cstates[1] = lnv_table_column_state_default();
    cstates[1].column_id = 1u; cstates[1].width_dip = 100.0f; cstates[1].hidden = false;
    cstates[2] = lnv_table_column_state_default();
    cstates[2].column_id = 2u; cstates[2].width_dip = 100.0f; cstates[2].hidden = true;
    LNV_CHECK_OK(lnv_table_view_set_column_states(f.ui, tbl, cstates, 3u));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r5:c3:k6:v999:s0"));

    /* Sort (reverse) + RESET -> content matches new order. */
    for (i = 0u; i < 40u; ++i) {
        lm.keys[i] = 40u - i;
        lm.vals[i] = (40u - i) * 10u;
    }
    if (lm.cb != NULL) {
        LnvListChange ch;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_RESET;
        lm.cb(lm.cb_user, &ch);
    }
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "k35:v350"));

    /* Filter (shrink to 3 rows) + RESET -> content matches filtered rows. */
    lm.count = 3u;
    lm.keys[0] = 77u; lm.vals[0] = 770u;
    if (lm.cb != NULL) {
        LnvListChange ch;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_RESET;
        lm.cb(lm.cb_user, &ch);
    }
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r0:c1:k77:v770"));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* The keys can stay the same while the contents change: a new model, and a sort without item_key. */
static void test_pro_table_same_keys_other_contents(void)
{
    ProFx_ f;
    LnvNode tbl = {0};
    Ki319ListModel_ ma, mb;
    Ki319TableDel_ cd;
    LnvTableCellDelegate del;
    LnvTableColumnDesc col;
    LnvListModelVtbl no_keys;
    uint64_t epoch = 0u;
    bool committed = false;
    int64_t tns = 1000000LL;
    uint32_t i;

    LNV_REQUIRE(pro_fx_init_(&f));
    no_keys = g_ki319_lm_vtbl_;
    no_keys.item_key = NULL;
    no_keys.index_of_key = NULL;
    memset(&ma, 0, sizeof(ma));
    ma.base.vtbl = &no_keys;
    ma.count = 6u;
    for (i = 0u; i < 6u; ++i) {
        ma.keys[i] = i + 1u;
        ma.vals[i] = i + 100u;
    }
    mb = ma;
    for (i = 0u; i < 6u; ++i) mb.vals[i] = i + 200u;
    memset(&cd, 0, sizeof(cd));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length_dp(254.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tbl));
    col = lnv_table_column_desc_default();
    col.column_id = 1u;
    col.title_utf8 = "A";
    col.width_dip = 100.0f;
    col.sortable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, &col, 1u));
    cd.tbl = tbl;
    del = lnv_table_cell_delegate_default();
    del.create_cell = ki319_cd_create_;
    del.bind_cell = ki319_cd_bind_;
    del.user = &cd;
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &del));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &ma.base));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r2:c1:k3:v102:s0"));

    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &mb.base));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r2:c1:k3:v202:s0"));

    LNV_CHECK_OK(lnv_table_view_request_sort(f.ui, tbl, 1u, LNV_SORT_DESC, &epoch));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    for (i = 0u; i < 6u; ++i) mb.vals[i] = 205u - i;
    LNV_CHECK_OK(lnv_table_view_commit_sort(f.ui, tbl, epoch, 1u, LNV_SORT_DESC, &committed));
    LNV_CHECK(committed);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r0:c1:k1:v205:s0"));
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r5:c1:k6:v200:s0"));

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* Every visible cell shows what the model says. */
static void ki319_check_rows_(LnvUi *ui, LnvNode tbl, const Ki319ListModel_ *lm, uint32_t rows, int line)
{
    uint32_t r;
    for (r = 0u; r < rows; ++r) {
        char want[64];
        snprintf(want, sizeof(want), "r%u:c1:k%u:v%u:s0", (unsigned)r, (unsigned)lm->keys[r], (unsigned)lm->vals[r]);
        if (!ki319_tree_has_text_(ui, tbl, want)) {
            fprintf(stderr, "  line %d: no cell shows %s\n", line, want);
            LNV_CHECK(false);
        }
    }
}

static void ki319_lm_tell_(Ki319ListModel_ *lm, uint32_t kind, uint32_t index, uint32_t to)
{
    LnvListChange ch;
    memset(&ch, 0, sizeof(ch));
    ch.kind = kind;
    ch.index = index;
    ch.count = 1u;
    ch.to_index = to;
    LNV_REQUIRE(lm->cb != NULL);
    lm->cb(lm->cb_user, &ch);
}

/* Several changes before the next frame, and states other than the data. */
static void test_pro_table_rebinds_what_changed(void)
{
    ProFx_ f;
    LnvNode tbl = {0};
    Ki319ListModel_ lm;
    Ki319TableDel_ cd;
    LnvTableCellDelegate del;
    LnvTableColumnDesc col;
    int64_t tns = 1000000LL;
    uint32_t i, k, v;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_ki319_lm_vtbl_;
    lm.count = 20u;
    for (i = 0u; i < 20u; ++i) {
        lm.keys[i] = i + 1u;
        lm.vals[i] = (i + 1u) * 10u;
    }
    memset(&cd, 0, sizeof(cd));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length_dp(254.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_ROW_HEIGHT, 20.0f));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tbl));
    col = lnv_table_column_desc_default();
    col.column_id = 1u;
    col.title_utf8 = "A";
    col.width_dip = 100.0f;
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, &col, 1u));
    cd.tbl = tbl;
    del = lnv_table_cell_delegate_default();
    del.create_cell = ki319_cd_create_;
    del.bind_cell = ki319_cd_bind_;
    del.user = &cd;
    LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &del));
    LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
    ki319_check_rows_(f.ui, tbl, &lm, 10u, __LINE__);

    /* Row 3 goes, what is row 5 now is updated, and a new row 3 puts that one back to where it was: row 6. */
    for (i = 3u; i < 19u; ++i) { lm.keys[i] = lm.keys[i + 1u]; lm.vals[i] = lm.vals[i + 1u]; }
    lm.count = 19u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_REMOVE, 3u, 0u);
    lm.vals[5] = 777u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_UPDATE, 5u, 0u);
    for (i = 19u; i > 3u; --i) { lm.keys[i] = lm.keys[i - 1u]; lm.vals[i] = lm.vals[i - 1u]; }
    lm.keys[3] = 40u; lm.vals[3] = 400u;
    lm.count = 20u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_INSERT, 3u, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    ki319_check_rows_(f.ui, tbl, &lm, 10u, __LINE__);

    /* Row 7 moves to 2, and what is row 7 now is updated. */
    k = lm.keys[7]; v = lm.vals[7];
    for (i = 7u; i > 2u; --i) { lm.keys[i] = lm.keys[i - 1u]; lm.vals[i] = lm.vals[i - 1u]; }
    lm.keys[2] = k; lm.vals[2] = v;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_MOVE, 7u, 2u);
    lm.vals[7] = 888u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_UPDATE, 7u, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    ki319_check_rows_(f.ui, tbl, &lm, 10u, __LINE__);

    /* A row goes and another one with its key takes its place. */
    lm.count = 19u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_REMOVE, 4u, 0u);
    lm.count = 20u;
    lm.vals[4] = 999u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_INSERT, 4u, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    ki319_check_rows_(f.ui, tbl, &lm, 10u, __LINE__);

    /* A row added below the visible ones binds nothing. */
    cd.bind_calls = 0u;
    lm.keys[20] = 60u; lm.vals[20] = 600u;
    lm.count = 21u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_INSERT, 20u, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK_EQ_U64(cd.bind_calls, 0u);

    /* The same keys all over again. */
    for (i = 0u; i < 21u; ++i) lm.vals[i] += 1u;
    ki319_lm_tell_(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    ki319_check_rows_(f.ui, tbl, &lm, 10u, __LINE__);

    /* Taken out of the selection by a screen reader, while another row is the primary one. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_MULTIPLE));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, 1u, true));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, 2u, false));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r1:c1:k2:v21:s1"));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(tbl, 2u), LNV_SEM_ACTION_DESELECT, NULL));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tbl, "r1:c1:k2:v21:s0"));

    cd.bind_calls = 0u;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tbl, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_RTL));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(cd.bind_calls >= 10u);
    cd.bind_calls = 0u;
    LNV_CHECK_OK(lnv_node_focus(f.ui, tbl, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_ROW_HEIGHT, 21.0f)); /* focus alone lays nothing out */
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(cd.bind_calls >= 9u);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_tree_rebinds_what_changed(void)
{
    ProFx_ f;
    LnvNode tv = {0};
    Ki319TreeModel_ tm;
    Ki319TreeDel_ td;
    LnvTreeViewDelegate del;
    LnvTreeChange ch;
    int64_t tns = 1000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&tm, 0, sizeof(tm));
    tm.base.vtbl = &g_ki319_tm_vtbl_;
    tm.root_count = 10u;
    memset(&td, 0, sizeof(td));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(224.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tv));
    td.tree = tv;
    del = lnv_tree_view_delegate_default();
    del.create_item = ki319_td_create_;
    del.bind_item = ki319_td_bind_;
    del.user = &td;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n2:v0:"));

    /* A node goes and another one with its id takes its place. */
    memset(&ch, 0, sizeof(ch));
    ch.count = 1u;
    ch.index = 1u;
    ch.kind = LNV_TREE_CHANGE_CHILDREN_REMOVE;
    LNV_REQUIRE(tm.cb != NULL);
    tm.cb(tm.cb_user, &ch);
    tm.ver[2] = 7u;
    ch.kind = LNV_TREE_CHANGE_CHILDREN_INSERT;
    tm.cb(tm.cb_user, &ch);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n2:v7:"));

    tm.ver[3] = 8u;
    ch.kind = LNV_TREE_CHANGE_RESET;
    tm.cb(tm.cb_user, &ch);
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n3:v8:"));

    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_MULTIPLE));
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 2ull, true));
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 3ull, false));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n2:v7:d0:e0:s1"));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(tv, 2u), LNV_SEM_ACTION_DESELECT, NULL));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(ki319_tree_has_text_(f.ui, tv, "n2:v7:d0:e0:s0"));

    td.bind_calls = 0u;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_RTL));
    pro_step_frame_(f.ui, 400.0f, 300.0f, tns += 16000000LL);
    LNV_CHECK(td.bind_calls >= 5u);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef enum CutDrag_ {
    CUT_SLIDER_, CUT_TEXT_AREA_, CUT_TEXT_FIELD_, CUT_RICH_TEXT_, CUT_TABLE_, CUT_DOCK_, CUT_COUNT_
} CutDrag_;

/* What a drag changes in this widget, as one number. */
static double cut_drag_read_(LnvUi *ui, LnvNode w, CutDrag_ kind, const uint32_t *selection_changes)
{
    if (kind == CUT_SLIDER_) return (double)lnv_node_get_float(ui, w, LNV_PROP_VALUE);
    if (kind == CUT_RICH_TEXT_) return (double)*selection_changes;
    if (kind == CUT_TEXT_AREA_ || kind == CUT_TEXT_FIELD_) {
        LnvSemanticInfo si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(w), &si));
        return (double)si.text_sel_start * 1000.0 + (double)si.text_sel_end;
    }
    if (kind == CUT_TABLE_) {
        LnvTableColumnState st = lnv_table_column_state_default();
        uint32_t n = 0u;
        LNV_CHECK_OK(lnv_table_view_get_column_states(ui, w, &st, 1u, &n));
        return (double)st.width_dip;
    }
    return (double)lnv_wds_state_gen_for_test_(ui, w);
}

static void cut_count_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

/* A widget is disabled or hidden in the middle of a drag. Back again, it must not follow a pointer without a button. */
static void check_cut_drag_(CutDrag_ kind, bool hide)
{
    static const LnvWidgetClassId types[CUT_COUNT_] = {
        LNV_WIDGET_SLIDER, LNV_WIDGET_TEXT_AREA, LNV_WIDGET_TEXT_FIELD,
        LNV_WIDGET_RICH_TEXT, LNV_WIDGET_TABLE_VIEW, LNV_WIDGET_DOCK_SPACE
    };
    static const char text[] = "aaaaaaaaaa aaaaaaaaaa aaaaaaaaaa aaaaaaaaaa";
    ProFx_ f;
    LnvNode w = {0u}, pa = {0u}, pb = {0u};
    LnvRect b;
    float x0 = 0.3f, y0 = 0.5f;
    double before, dragged, stopped, after;
    uint32_t selections = 0u;
    int64_t ts = 10;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, true));
    LNV_REQUIRE(lnv_node_create(f.ui, types[kind], &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, w, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, w, LNV_PROP_HEIGHT, lnv_length_dp(kind == CUT_SLIDER_ ? 30.0f : 120.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, w));
    if (kind == CUT_TEXT_AREA_) {
        LNV_CHECK_OK(lnv_text_area_set_text(f.ui, w, text, sizeof(text) - 1u));
        y0 = 0.1f;
    } else if (kind == CUT_TEXT_FIELD_) {
        LNV_CHECK_OK(lnv_node_set_string(f.ui, w, LNV_PROP_TEXT, text));
    } else if (kind == CUT_RICH_TEXT_) {
        LnvRichTextSpan sp;
        memset(&sp, 0, sizeof(sp));
        sp.text_utf8 = text;
        sp.text_len = (uint32_t)sizeof(text) - 1u;
        LNV_CHECK_OK(lnv_rich_text_set_spans(f.ui, w, &sp, 1u));
        LNV_CHECK_OK(lnv_node_on(f.ui, w, LNV_UI_EVENT_SELECTION_CHANGE, 0u, cut_count_cb_, &selections, NULL));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, w, LNV_PROP_SELECTABLE, true));
        y0 = 0.05f;
    } else if (kind == CUT_TABLE_) {
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        col.column_id = 1u;
        col.title_utf8 = "A";
        col.width_dip = 90.0f;
        col.resizable = true;
        LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, w, &col, 1u));
        y0 = 0.1f;
    } else if (kind == CUT_DOCK_) {
        LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pa) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pb) == LNV_OK);
        pd.panel_id = "left";
        pd.title_utf8 = "Left";
        pd.content = pa;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, w, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        pd.panel_id = "right";
        pd.title_utf8 = "Right";
        pd.content = pb;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, w, &pd, "left", LNV_DOCK_DROP_RIGHT, 0.5f));
        x0 = 0.5f;
    }
    ta_step_frame_(f.ui, 500.0f, 400.0f, ts += 16);
    b = lnv_node_window_bounds(f.ui, w);
    before = cut_drag_read_(f.ui, w, kind, &selections);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, b.x + b.w * x0, b.y + b.h * y0, 1u, 0.0f, ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ts += 16);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_NONE, b.x + b.w * (x0 + 0.1f), b.y + b.h * y0, 0u, 0.0f, ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ts += 16);
    dragged = cut_drag_read_(f.ui, w, kind, &selections);
    if (dragged == before) fprintf(stderr, "  widget %d: the drag did nothing\n", (int)kind);
    LNV_CHECK(dragged != before);

    if (hide) LNV_CHECK_OK(lnv_node_set_enum(f.ui, w, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN));
    else LNV_CHECK_OK(lnv_node_set_bool(f.ui, w, LNV_PROP_ENABLED, false));
    ta_step_frame_(f.ui, 500.0f, 400.0f, ts += 16);
    if (hide) LNV_CHECK_OK(lnv_node_set_enum(f.ui, w, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
    else LNV_CHECK_OK(lnv_node_set_bool(f.ui, w, LNV_PROP_ENABLED, true));
    ta_step_frame_(f.ui, 500.0f, 400.0f, ts += 16);
    stopped = cut_drag_read_(f.ui, w, kind, &selections);
    ta_push_ptr_(f.ui, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_NONE, b.x + b.w * (x0 + 0.2f), b.y + b.h * y0, 0u, 0.0f, ts);
    ta_step_frame_(f.ui, 500.0f, 400.0f, ts += 16);
    after = cut_drag_read_(f.ui, w, kind, &selections);
    if (after != stopped) {
        fprintf(stderr, "  widget %d, %s: %g became %g without a button\n", (int)kind, hide ? "hidden" : "disabled", stopped, after);
    }
    LNV_CHECK(after == stopped);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_drag_ends_when_disabled_or_hidden(void)
{
    int k;
    for (k = 0; k < (int)CUT_COUNT_; ++k) {
        check_cut_drag_((CutDrag_)k, false);
        check_cut_drag_((CutDrag_)k, true);
    }
}

typedef struct SbHostImeRec_ {
    LnvTextInputConfig cfg;
    uint32_t calls;
} SbHostImeRec_;

static LnvResult sb_mock_set_text_input_ex_(void *user, LnvViewportId viewport, const LnvTextInputConfig *cfg)
{
    SbHostImeRec_ *r = (SbHostImeRec_ *)user;
    LNV_UNUSED(viewport);
    if (r != NULL && cfg != NULL) {
        r->cfg = *cfg;
        r->calls++;
    }
    return LNV_OK;
}

static void test_pro_spin_box_text_input(void)
{
    ProFx_ f;
    SbHostImeRec_ ime;
    LnvUiHostServices host;
    LnvNode box = {0u}, sb = {0u}, btn = {0u};
    LnvValue thv;
    LnvRect wb;
    uint32_t calls;
    int64_t ts = 1000000LL;

    memset(&ime, 0, sizeof(ime));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &ime;
    host.set_text_input_ex = sb_mock_set_text_input_ex_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, false));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, box, LNV_PROP_FOCUSABLE, true));
    memset(&thv, 0, sizeof(thv));
    thv.type = LNV_VALUE_THICKNESS;
    thv.u.thickness = lnv_thickness(40.0f, 30.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, box, LNV_PROP_PADDING, &thv));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sb, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sb, LNV_PROP_HEIGHT, lnv_length_dp(34.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, box));
    LNV_CHECK_OK(lnv_node_append(f.ui, box, sb));
    LNV_CHECK_OK(lnv_node_append(f.ui, box, btn));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts);
    wb = lnv_node_window_bounds(f.ui, sb);

    /* Focus gained asks for decimal input inside the box. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_TAB));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK(ime.calls > 0u && ime.cfg.enabled);
    LNV_CHECK_EQ_INT(ime.cfg.kind, LNV_TEXT_INPUT_DECIMAL);
    LNV_CHECK(!ime.cfg.autocorrect);
    LNV_CHECK(ime.cfg.caret_dip.x >= wb.x && ime.cfg.caret_dip.x < wb.x + wb.w);
    LNV_CHECK(ime.cfg.caret_dip.y >= wb.y && ime.cfg.caret_dip.y < wb.y + wb.h);
    LNV_CHECK(ime.cfg.caret_dip.w > 0.0f && ime.cfg.caret_dip.h > 0.0f);

    /* Focus lost to another non-text control turns it off; later value writes do not reopen it. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_TAB));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK(!ime.cfg.enabled);
    calls = ime.calls;
    LNV_CHECK_OK(lnv_spin_box_set_value(f.ui, sb, 12.0));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK_EQ_U64(ime.calls, calls);
    LNV_CHECK(!ime.cfg.enabled);

    /* Disabling a focused SpinBox turns text input off even when focus falls back to a focusable parent. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_POINTER));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK(ime.cfg.enabled);
    LNV_CHECK_EQ_INT(ime.cfg.kind, LNV_TEXT_INPUT_DECIMAL);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, sb, LNV_PROP_ENABLED, false));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, box.id);
    LNV_CHECK(!ime.cfg.enabled);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, sb, LNV_PROP_ENABLED, true));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK(!ime.cfg.enabled);

    /* Destroying a focused SpinBox turns text input off even when focus falls back to a focusable parent. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_TAB));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK(ime.cfg.enabled);
    LNV_CHECK_EQ_INT(ime.cfg.kind, LNV_TEXT_INPUT_DECIMAL);
    lnv_node_destroy(f.ui, sb);
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, box.id);
    LNV_CHECK(!ime.cfg.enabled);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct DestroyTypingSpy_ {
    uint32_t changes;
    uint32_t commits;
    uint32_t selects;
} DestroyTypingSpy_;

static void dt_on_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((DestroyTypingSpy_ *)user)->changes++;
}

static void dt_on_commit_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((DestroyTypingSpy_ *)user)->commits++;
}

static void dt_on_select_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((DestroyTypingSpy_ *)user)->selects++;
}

static void test_pro_destroy_while_typing_no_events(void)
{
    static const char *const k_items[] = {"Alpha", "Beta", "Gamma"};
    ProFx_ f;
    LnvStore *store = NULL;
    LnvEvent tev;
    int64_t ts = 1000000LL;
    uint32_t via_parent;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_store_create(f.ctx, NULL, &store) == LNV_OK);

    /* Both direct destruction and destroying an ancestor must stay silent; normal blur still commits. */
    for (via_parent = 0u; via_parent < 2u; ++via_parent) {
        LnvNode host = {0u}, sb = {0u}, cb_f = {0u}, cb_e = {0u}, other = {0u};
        DestroyTypingSpy_ spy_sb, spy_f, spy_e;
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvValue sv_in, mv;

        memset(&spy_sb, 0, sizeof(spy_sb));
        memset(&spy_f, 0, sizeof(spy_f));
        memset(&spy_e, 0, sizeof(spy_e));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &host) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &other) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, other));

        /* 1. SpinBox: type "7" then destroy. */
        memset(&sv_in, 0, sizeof(sv_in));
        sv_in.type = LNV_VALUE_FLOAT;
        sv_in.u.f = 2.0f;
        LNV_CHECK_OK(lnv_store_set(store, "spin", &sv_in));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, host, sb));
        bd.model = lnv_store_model(store);
        bd.path = "spin";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, sb, LNV_PROP_VALUE, &bd, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_CHANGE, 0u, dt_on_change_, &spy_sb, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_VALUE_COMMITTED, 0u, dt_on_commit_, &spy_sb, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_TAB));
        memset(&tev, 0, sizeof(tev));
        tev.type = LNV_EVENT_TEXT_INPUT;
        tev.u.text.text = "7";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        lnv_node_destroy(f.ui, via_parent ? host : sb);
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_EQ_U64(spy_sb.changes, 0u);
        LNV_CHECK_EQ_U64(spy_sb.commits, 0u);
        memset(&mv, 0, sizeof(mv));
        LNV_CHECK_OK(lnv_store_get(store, "spin", &mv));
        LNV_CHECK_NEAR(mv.u.f, 2.0f, 1e-5f);

        if (via_parent) {
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &host) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        }

        /* 2. Filterable ComboBox: type "Be" (matches Beta) then destroy. */
        memset(&sv_in, 0, sizeof(sv_in));
        sv_in.type = LNV_VALUE_INT32;
        sv_in.u.i = -1;
        LNV_CHECK_OK(lnv_store_set(store, "sel", &sv_in));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb_f) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb_f, LNV_PROP_FILTERABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb_f, k_items, 3u));
        LNV_CHECK_OK(lnv_node_append(f.ui, host, cb_f));
        bd.path = "sel";
        LNV_CHECK_OK(lnv_node_bind(f.ui, cb_f, LNV_PROP_SELECTED_INDEX, &bd, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, cb_f, LNV_UI_EVENT_CHANGE, 0u, dt_on_change_, &spy_f, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, cb_f, LNV_UI_EVENT_SELECTION_CHANGE, 0u, dt_on_select_, &spy_f, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, cb_f, LNV_FOCUS_TAB));
        tev.u.text.text = "Be";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        lnv_node_destroy(f.ui, via_parent ? host : cb_f);
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_EQ_U64(spy_f.changes, 0u);
        LNV_CHECK_EQ_U64(spy_f.selects, 0u);
        memset(&mv, 0, sizeof(mv));
        LNV_CHECK_OK(lnv_store_get(store, "sel", &mv));
        LNV_CHECK_EQ_INT(mv.u.i, -1);

        if (via_parent) {
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &host) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, host));
        }

        /* 3. Editable ComboBox: type "Custom" then destroy. */
        memset(&sv_in, 0, sizeof(sv_in));
        sv_in.type = LNV_VALUE_STRING;
        sv_in.u.str.ptr = "Alpha";
        sv_in.u.str.len = 5u;
        LNV_CHECK_OK(lnv_store_set(store, "txt", &sv_in));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb_e) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb_e, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb_e, k_items, 3u));
        LNV_CHECK_OK(lnv_node_append(f.ui, host, cb_e));
        bd.path = "txt";
        LNV_CHECK_OK(lnv_node_bind(f.ui, cb_e, LNV_PROP_TEXT, &bd, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, cb_e, LNV_UI_EVENT_CHANGE, 0u, dt_on_change_, &spy_e, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, cb_e, LNV_UI_EVENT_SELECTION_CHANGE, 0u, dt_on_select_, &spy_e, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, cb_e, LNV_FOCUS_TAB));
        tev.u.text.text = "Custom";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        lnv_node_destroy(f.ui, via_parent ? host : cb_e);
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_EQ_U64(spy_e.changes, 0u);
        LNV_CHECK_EQ_U64(spy_e.selects, 0u);
        memset(&mv, 0, sizeof(mv));
        LNV_CHECK_OK(lnv_store_get(store, "txt", &mv));
        LNV_CHECK(mv.u.str.ptr != NULL && mv.u.str.len == 5u && memcmp(mv.u.str.ptr, "Alpha", 5u) == 0);

        if (!via_parent) lnv_node_destroy(f.ui, host);
        lnv_node_destroy(f.ui, other);

        /* 4. PropertyGrid with active inline TextField editor: destroying must not commit or emit onChange. */
        {
            LnvNode pg_host = {0u}, pg = {0u}, target = {0u};
            LnvPropertySource *src = NULL;
            DestroyTypingSpy_ spy_pg;
            LnvRect pb;
            LnvEvent pe;
            uint32_t vis = 0u, ri, text_row = UINT32_MAX, ed_prop = 0u, ed_row = 0u;
            memset(&spy_pg, 0, sizeof(spy_pg));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &pg_host) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &target) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(f.ui, target, LNV_PROP_TEXT, "orig"));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
            LNV_CHECK_OK(lnv_property_source_from_ui_node(f.ui, target, &src));
            LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, pg, src));
            LNV_CHECK_OK(lnv_node_set_string(f.ui, pg, LNV_PROP_FILTER_TEXT, "text"));
            LNV_CHECK_OK(lnv_node_on(f.ui, pg, LNV_UI_EVENT_CHANGE, 0u, dt_on_change_, &spy_pg, NULL));
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, target));
            LNV_CHECK_OK(lnv_node_append(f.ui, pg_host, pg));
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, pg_host));
            pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);

            LNV_CHECK_OK(lnv_property_grid_visible_count(f.ui, pg, &vis));
            for (ri = 0u; ri < vis; ++ri) {
                LnvPropertyEntry ent;
                bool is_grp = false;
                if (lnv_property_grid_get_visible_entry(f.ui, pg, ri, &ent, &is_grp) == LNV_OK &&
                    !is_grp && ent.id == LNV_PROP_TEXT) {
                    text_row = ri;
                    break;
                }
            }
            LNV_REQUIRE(text_row != UINT32_MAX);
            pb = lnv_node_window_bounds(f.ui, pg);
            memset(&pe, 0, sizeof(pe));
            pe.type = LNV_EVENT_POINTER_DOWN;
            pe.timestamp_ns = ts += 1000000LL;
            pe.u.pointer.pointer_id = 1u;
            pe.u.pointer.button = LNV_BUTTON_LEFT;
            pe.u.pointer.clicks = 1u;
            pe.u.pointer.x = pb.x + pb.w * 0.72f;
            pe.u.pointer.y = pb.y + ((float)text_row + 0.5f) * 28.0f;
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
            pe.type = LNV_EVENT_POINTER_UP;
            pe.timestamp_ns = ts += 100000LL;
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &pe));
            pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
            LNV_REQUIRE(lnv_wpg_active_editor_for_test_(f.ui, pg, &ed_prop, &ed_row));
            LNV_CHECK_EQ_U64(ed_prop, LNV_PROP_TEXT);

            memset(&tev, 0, sizeof(tev));
            tev.type = LNV_EVENT_TEXT_INPUT;
            tev.u.text.text = "X";
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
            pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
            LNV_CHECK(strcmp(lnv_node_get_string(f.ui, target, LNV_PROP_TEXT, NULL), "orig") == 0);
            spy_pg.changes = 0u;

            lnv_node_destroy(f.ui, via_parent ? pg_host : pg);
            LNV_CHECK_EQ_U64(spy_pg.changes, 0u);
            LNV_CHECK(strcmp(lnv_node_get_string(f.ui, target, LNV_PROP_TEXT, NULL), "orig") == 0);
            if (!via_parent) lnv_node_destroy(f.ui, pg_host);
            lnv_node_destroy(f.ui, target);
            lnv_property_source_destroy(src);
        }
    }

    /* Sanity check: normal blur (not destroy) still commits for both SpinBox and ComboBox. */
    {
        LnvNode sb = {0u}, cb = {0u}, other = {0u};
        DestroyTypingSpy_ spy_sb, spy_cb;
        double v = 0.0;
        memset(&spy_sb, 0, sizeof(spy_sb));
        memset(&spy_cb, 0, sizeof(spy_cb));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &other) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, true));
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 3u));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, -1));
        LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_CHANGE, 0u, dt_on_change_, &spy_sb, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, sb, LNV_UI_EVENT_VALUE_COMMITTED, 0u, dt_on_commit_, &spy_sb, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, cb, LNV_UI_EVENT_CHANGE, 0u, dt_on_change_, &spy_cb, NULL));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, other));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);

        LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_TAB));
        memset(&tev, 0, sizeof(tev));
        tev.type = LNV_EVENT_TEXT_INPUT;
        tev.u.text.text = "7";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, other, LNV_FOCUS_TAB));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &v));
        LNV_CHECK_NEAR(v, 7.0, 1e-9);
        LNV_CHECK_EQ_U64(spy_sb.changes, 1u);
        LNV_CHECK_EQ_U64(spy_sb.commits, 1u);

        LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_TAB));
        tev.u.text.text = "Be";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &tev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, other, LNV_FOCUS_TAB));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
        LNV_CHECK_EQ_U64(spy_cb.changes, 1u);
    }

    lnv_store_destroy(store);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_combo_box_tab_index(void)
{
    static const char *const k_items[] = {"One", "Two", "Three"};
    ProFx_ f;
    LnvNode before = {0u}, cb = {0u}, after = {0u}, tf;
    LnvEvent kev;
    int64_t ts = 1000000LL;
    uint32_t i;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &before) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &after) == LNV_OK);
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 3u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, before));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, after));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts);

    tf = lnv_node_first_child(f.ui, cb);
    LNV_REQUIRE(tf.id != 0u);

    /* Setting tabIndex = -1 AFTER filterable=true (when combo already has tabIndex = -1 internally)
     * must still propagate -1 to the internal TextField so Tab skips it. */
    memset(&kev, 0, sizeof(kev));
    kev.type = LNV_EVENT_KEY_DOWN;
    kev.u.key.key = LNV_KEY_TAB;

    for (i = 0u; i < 4u; ++i) {
        static const int32_t indices[] = {-1, 4, -1, 0};
        LnvSemanticInfo si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_TAB_INDEX, indices[i]));
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_TAB_INDEX), indices[i]);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tf, LNV_PROP_TAB_INDEX), indices[i]);

        /* Screen reader still sees the ComboBox (LNV_UI_NODE_FLAG_NO_TAB does not hide semantics). */
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &si));
        LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_COMBO_BOX);
        LNV_CHECK((si.base.states & LNV_SEM_STATE_FOCUSABLE) != 0u);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(cb), LNV_SEM_ACTION_FOCUS, NULL));
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, tf.id);

        /* Direct programmatic focus on ComboBox still forwards to internal TextField. */
        LNV_CHECK_OK(lnv_node_focus(f.ui, before, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_PROGRAM));
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, tf.id);

        LNV_CHECK_OK(lnv_node_focus(f.ui, before, LNV_FOCUS_TAB));
        kev.u.key.mods = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, indices[i] == 0 ? tf.id : after.id);

        LNV_CHECK_OK(lnv_node_focus(f.ui, before, LNV_FOCUS_TAB));
        kev.u.key.mods = LNV_MOD_SHIFT;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, indices[i] == 4 ? tf.id : after.id);
    }

    /* Setting tabIndex BEFORE enabling editable must propagate to the newly created TextField,
     * and turning editable off must restore the application's tabIndex on the ComboBox. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_FILTERABLE, false));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_TAB_INDEX, -1));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, true));
    tf = lnv_node_first_child(f.ui, cb);
    LNV_REQUIRE(tf.id != 0u);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tf, LNV_PROP_TAB_INDEX), -1);
    LNV_CHECK_OK(lnv_node_focus(f.ui, before, LNV_FOCUS_TAB));
    kev.u.key.mods = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, after.id);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, false));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_TAB_INDEX), -1);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_TAB_INDEX, 2));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, true));
    tf = lnv_node_first_child(f.ui, cb);
    LNV_REQUIRE(tf.id != 0u);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tf, LNV_PROP_TAB_INDEX), 2);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, false));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_TAB_INDEX), 2);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

static void test_pro_combo_box_popup_width_follows(void)
{
    static const char *const k_items[] = {"Alpha", "Beta", "Gamma"};
    ProFx_ f;
    LnvNode cb = {0u}, pop, list;
    int64_t ts = 1000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 3u));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));

    /* Opened before the first layout: width is unknown at open time, then follows after layout. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_OPEN, true));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    LNV_REQUIRE(f.ui->popups.count == 1u);
    pop = LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, 0u)->content;
    list = lnv_node_first_child(f.ui, pop);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, pop).w, 260.0f, 0.5f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, list).w, 254.0f, 0.5f);

    /* Growing width while open widens the popup and its list. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(340.0f)));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, pop).w, 340.0f, 0.5f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, list).w, 334.0f, 0.5f);

    /* Shrinking width while open narrows the popup, and below 120dp falls back to 180dp. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, pop).w, 150.0f, 0.5f);

    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_WIDTH, lnv_length_dp(90.0f)));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, pop).w, 180.0f, 0.5f);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_OPEN, false));
    pro_step_frame_(f.ui, 600.0f, 400.0f, ts += 1000000LL);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct CbSelMutModel_ {
    LnvModel base;
    LnvUi *ui;
    LnvNode cb;
    int32_t value;
    int action; /* 0: none, 1: set editable=false, 2: set text="Override" */
    uint32_t calls;
} CbSelMutModel_;

static LnvResult cb_selmut_get_(LnvModel *m, const char *path, LnvValue *out)
{
    CbSelMutModel_ *s = (CbSelMutModel_ *)m;
    LNV_UNUSED(path);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_INT32;
    out->u.i = s->value;
    return LNV_OK;
}

static LnvResult cb_selmut_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    CbSelMutModel_ *s = (CbSelMutModel_ *)m;
    int act = s->action;
    LNV_UNUSED(path);
    if (val != NULL && val->type == LNV_VALUE_INT32) s->value = val->u.i;
    s->calls++;
    s->action = 0; /* run once so follow-up writes do not recurse infinitely */
    if (act == 1) {
        (void)lnv_node_set_bool(s->ui, s->cb, LNV_PROP_EDITABLE, false);
    } else if (act == 2) {
        (void)lnv_node_set_string(s->ui, s->cb, LNV_PROP_TEXT, "Override");
    }
    return LNV_OK;
}

static LnvResult cb_selmut_sub_(LnvModel *m, const char *p, LnvModelChangedFn fn, void *u, uint64_t *t)
{
    LNV_UNUSED(m);
    LNV_UNUSED(p);
    LNV_UNUSED(fn);
    LNV_UNUSED(u);
    *t = 1u;
    return LNV_OK;
}

static void cb_selmut_unsub_(LnvModel *m, uint64_t t)
{
    LNV_UNUSED(m);
    LNV_UNUSED(t);
}

static void test_pro_combo_box_selected_index_cb_mutates(void)
{
    static const LnvModelVtbl k_vt = {
        (uint32_t)sizeof(LnvModelVtbl), cb_selmut_get_, cb_selmut_set_, cb_selmut_sub_, cb_selmut_unsub_
    };
    static const char *const k_items[] = {"Alpha", "Beta", "Gamma"};
    int action, via;

    /* action=1: model sets editable=false inside selectedIndex write;
     * action=2: model sets text="Override" inside selectedIndex write.
     * via=0: set_string(TEXT,"Beta"); via=1: user selects item via key; via=2: user types "Beta"+Enter. */
    for (action = 1; action <= 2; ++action) {
        for (via = 0; via < 3; ++via) {
            ProFx_ f;
            CbSelMutModel_ m;
            LnvBindingDesc bd = lnv_binding_desc_default();
            LnvNode cb = {0u}, tf;
            int64_t ts = 1000000LL;

            LNV_REQUIRE(pro_fx_init_(&f));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
            LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 3u));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, true));
            LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 0));
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));

            memset(&m, 0, sizeof(m));
            m.base.vtbl = &k_vt;
            m.ui = f.ui;
            m.cb = cb;
            m.value = 0;
            bd.model = &m.base;
            bd.path = "sel";
            bd.mode = LNV_BINDING_TWO_WAY;
            LNV_CHECK_OK(lnv_node_bind(f.ui, cb, LNV_PROP_SELECTED_INDEX, &bd, NULL));
            pro_step_frame_(f.ui, 400.0f, 300.0f, ts);

            if (via > 0) {
                LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_TAB));
                pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
            }
            if (via == 2) {
                LnvEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.u.key.key = (LnvKey)'a';
                ev.u.key.mods = LNV_MOD_PRIMARY;
                LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_TEXT_INPUT;
                ev.u.text.text = "Beta";
                LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
                pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
            }

            m.action = action;
            m.calls = 0u;
            if (via == 0) {
                LNV_CHECK_OK(lnv_node_set_string(f.ui, cb, LNV_PROP_TEXT, "Beta"));
            } else {
                LnvEvent kev;
                memset(&kev, 0, sizeof(kev));
                kev.type = LNV_EVENT_KEY_DOWN;
                kev.u.key.key = (via == 1) ? LNV_KEY_DOWN : LNV_KEY_RETURN;
                LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
                pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
                if (via == 1) {
                    /* Down opens popup and highlights Beta (or moves highlight); confirm with Return. */
                    if (lnv_node_get_bool(f.ui, cb, LNV_PROP_OPEN)) {
                        kev.u.key.key = LNV_KEY_RETURN;
                        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &kev));
                        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 1000000LL);
                    }
                }
            }
            LNV_CHECK(m.calls > 0u);
            tf = lnv_node_first_child(f.ui, cb);
            if (action == 1) {
                LNV_CHECK(!lnv_node_get_bool(f.ui, cb, LNV_PROP_EDITABLE));
                LNV_CHECK_EQ_U64(tf.id, 0u);
                LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
            } else {
                LNV_REQUIRE(tf.id != 0u);
                LNV_CHECK(strcmp(lnv_node_get_string(f.ui, cb, LNV_PROP_TEXT, NULL), "Override") == 0);
                LNV_CHECK(strcmp(lnv_node_get_string(f.ui, tf, LNV_PROP_TEXT, NULL), "Override") == 0);
                LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), -1);
            }

            pro_fx_destroy_(&f);
            LNV_CHECK(f.stats.live_allocs == 0);
        }
    }
}

static void test_pro_combo_box_readonly_to_editable_text(void)
{
    static const char *const k_items[] = {"red", "green", "blue"};
    static CbBound_ b;
    int mode, order;

    /* 1. Main rule: read-only (or filterable) with an item selected, then editable=true in a later update
     *    writes that item's text to LNV_PROP_TEXT and back to a two-way model. */
    for (mode = 0; mode < 3; ++mode) {
        LNV_REQUIRE(cb_bound_open_(&b, 1, "old"));
        LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
        if (mode == 1) LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_FILTERABLE, true));
        if (mode == 2) {
            /* Previously editable with "old", then switched to read-only and item 1 selected. */
            LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
            cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
            cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
            cb_bound_step_(&b);
            LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, false));
            cb_bound_set_(&b, "i", 1, NULL);
            cb_bound_step_(&b);
        } else {
            cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
            cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
            cb_bound_step_(&b);
        }
        LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
        cb_bound_step_(&b);
        CB_IS("green", 1, 1, "green");
        LNV_CHECK(strcmp(lnv_node_get_string(b.f.ui, b.cb, LNV_PROP_TEXT, NULL), "green") == 0);
        cb_bound_close_(&b);
    }

    /* 2. Last write wins (direct API): changing text while read-only after selectedIndex wins over selection
     *    (even across updates); writing the same local string is not a change, so selection wins. */
    {
        static const struct {
            const char *txt;
            const char *want_txt;
            int32_t want_idx;
            bool step_before_editable;
            bool same_local_text;
        } k_cases[] = {
            {"custom", "custom", -1, false, false},
            {"custom", "custom", -1, true, false},  /* last write wins even across updates */
            {"old", "green", 1, false, true},       /* rewriting identical local text is not a change */
            {"blue", "blue", 2, false, false},      /* matches an item */
            {"", "", -1, false, false},             /* explicitly cleared to empty */
        };
        size_t ci;
        for (ci = 0u; ci < sizeof(k_cases) / sizeof(k_cases[0]); ++ci) {
            LNV_REQUIRE(cb_bound_open_(&b, 1, "old"));
            LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
            cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
            cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
            cb_bound_step_(&b);
            if (k_cases[ci].same_local_text) {
                LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, "old"));
                LNV_CHECK_OK(lnv_node_set_int(b.f.ui, b.cb, LNV_PROP_SELECTED_INDEX, 1));
            }
            LNV_CHECK_OK(lnv_node_set_string(b.f.ui, b.cb, LNV_PROP_TEXT, k_cases[ci].txt));
            if (k_cases[ci].step_before_editable) cb_bound_step_(&b);
            LNV_CHECK_OK(lnv_node_set_bool(b.f.ui, b.cb, LNV_PROP_EDITABLE, true));
            cb_bound_step_(&b);
            CB_IS(k_cases[ci].want_txt, k_cases[ci].want_idx, k_cases[ci].want_idx, k_cases[ci].want_txt);
            cb_bound_close_(&b);
        }
    }

    /* 3. Exception (bindings): same update changes both editable and text via model in either binding order,
     *    versus changing only editable (text model unchanged -> item text written back). */
    for (order = 0; order < 2; ++order) {
        int with_new_text;
        for (with_new_text = 0; with_new_text < 2; ++with_new_text) {
            LnvValue bv;
            LNV_REQUIRE(cb_bound_open_(&b, 1, "old"));
            LNV_CHECK_OK(lnv_combo_box_set_items(b.f.ui, b.cb, k_items, 3u));
            memset(&bv, 0, sizeof(bv));
            bv.type = LNV_VALUE_BOOL;
            bv.u.b = false;
            LNV_CHECK_OK(lnv_store_set(b.store, "e", &bv));
            if (order == 0) {
                cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
                cb_bound_bind_(&b, LNV_PROP_EDITABLE, "e");
            } else {
                cb_bound_bind_(&b, LNV_PROP_EDITABLE, "e");
                cb_bound_bind_(&b, LNV_PROP_TEXT, "t");
            }
            cb_bound_bind_(&b, LNV_PROP_SELECTED_INDEX, "i");
            cb_bound_step_(&b);

            bv.u.b = true;
            if (order == 0) {
                if (with_new_text) cb_bound_set_(&b, "t", 0, "custom");
                LNV_CHECK_OK(lnv_store_set(b.store, "e", &bv));
            } else {
                LNV_CHECK_OK(lnv_store_set(b.store, "e", &bv));
                if (with_new_text) cb_bound_set_(&b, "t", 0, "custom");
            }
            cb_bound_step_(&b);
            if (with_new_text) {
                CB_IS("custom", -1, -1, "custom");
            } else {
                CB_IS("green", 1, 1, "green");
            }
            cb_bound_close_(&b);
        }
    }
}

typedef struct CbSwapModel_ {
    LnvListModel base;
    uint32_t count;
    int32_t live_subs;
    int32_t sub_calls;
    int32_t unsub_calls;
    LnvUi *ui;
    LnvNode cb;
    LnvListModel *reenter_model;
    LnvResult (*reenter_fmt)(void *, const LnvListModel *, uint32_t, LnvStrBuf *);
    const char *const *reenter_items;
    uint32_t reenter_item_count;
    int32_t reenter_select;
    bool reenter_destroy;
    bool on_subscribe;
    bool refuse;                  /* the next subscription fails */
} CbSwapModel_;

static uint32_t cb_swap_count_(const LnvListModel *m)
{
    return ((const CbSwapModel_ *)m)->count;
}

static LnvResult cb_swap_fmt_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    char buf[32];
    LNV_UNUSED(user);
    LNV_UNUSED(m);
    (void)snprintf(buf, sizeof(buf), "M%u", (unsigned)index);
    return lnv_strbuf_append_cstr(out, buf);
}

static void cb_swap_fire_reentry_(CbSwapModel_ *sm)
{
    if (sm->reenter_destroy) {
        sm->reenter_destroy = false;
        (void)lnv_node_destroy(sm->ui, sm->cb);
    } else if (sm->reenter_items != NULL) {
        const char *const *items = sm->reenter_items;
        uint32_t count = sm->reenter_item_count;
        int32_t sel = sm->reenter_select;
        sm->reenter_items = NULL;
        (void)lnv_combo_box_set_items(sm->ui, sm->cb, items, count);
        if (sel >= 0) (void)lnv_node_set_int(sm->ui, sm->cb, LNV_PROP_SELECTED_INDEX, sel);
    } else if (sm->reenter_model != NULL) {
        LnvListModel *next = sm->reenter_model;
        int32_t sel = sm->reenter_select;
        sm->reenter_model = NULL;
        (void)lnv_combo_box_set_model(sm->ui, sm->cb, next, sm->reenter_fmt, NULL);
        if (sel >= 0) (void)lnv_node_set_int(sm->ui, sm->cb, LNV_PROP_SELECTED_INDEX, sel);
    }
}

static LnvResult cb_swap_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    CbSwapModel_ *sm = (CbSwapModel_ *)m;
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    if (sm->refuse) {
        sm->refuse = false;
        return LNV_ERR_OUT_OF_MEMORY;
    }
    sm->sub_calls++;
    sm->live_subs++;
    *out_token = (uint64_t)sm->sub_calls;
    if (sm->on_subscribe) cb_swap_fire_reentry_(sm);
    return LNV_OK;
}

static void cb_swap_unsub_(LnvListModel *m, uint64_t token)
{
    CbSwapModel_ *sm = (CbSwapModel_ *)m;
    LNV_UNUSED(token);
    sm->unsub_calls++;
    sm->live_subs--;
    if (!sm->on_subscribe) cb_swap_fire_reentry_(sm);
}

static const LnvListModelVtbl k_cb_swap_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    cb_swap_count_,
    NULL, NULL, NULL,
    cb_swap_sub_,
    cb_swap_unsub_
};

static void test_pro_combo_box_unsubscribe_reentry_source_swap(void)
{
    static const char *const k_three[] = {"alpha", "beta", "gamma"};
    static const char *const k_one[] = {"only"};

    /* Case A: set_model(m2) where m1->unsubscribe switches to static items (3 items). */
    {
        ProFx_ f;
        LnvNode cb = {0u};
        CbSwapModel_ m1, m2;
        LnvSemanticInfo si = lnv_semantic_info_init();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);

        memset(&m1, 0, sizeof(m1));
        memset(&m2, 0, sizeof(m2));
        m1.base.vtbl = &k_cb_swap_vtbl_;
        m2.base.vtbl = &k_cb_swap_vtbl_;
        m1.count = 4u;
        m2.count = 5u;
        m1.ui = f.ui;
        m1.cb = cb;

        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m1.base, cb_swap_fmt_, NULL));
        m1.reenter_items = k_three;
        m1.reenter_item_count = 3u;
        m1.reenter_select = 2;
        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m2.base, cb_swap_fmt_, NULL));
        LNV_CHECK_EQ_INT(m1.live_subs, 0);
        LNV_CHECK_EQ_INT(m2.live_subs, 0);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 2);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &si));
        LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, "gamma") == 0);
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
        pro_step_frame_(f.ui, 300.0f, 200.0f, 2000000LL);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 2);
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Case B: set_items(1) where m1->unsubscribe switches to m2 (5 items, sel=3). */
    {
        ProFx_ f;
        LnvNode cb = {0u};
        CbSwapModel_ m1, m2;
        LnvSemanticInfo si = lnv_semantic_info_init();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);

        memset(&m1, 0, sizeof(m1));
        memset(&m2, 0, sizeof(m2));
        m1.base.vtbl = &k_cb_swap_vtbl_;
        m2.base.vtbl = &k_cb_swap_vtbl_;
        m1.count = 4u;
        m2.count = 5u;
        m1.ui = f.ui;
        m1.cb = cb;

        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m1.base, cb_swap_fmt_, NULL));
        m1.reenter_model = &m2.base;
        m1.reenter_fmt = cb_swap_fmt_;
        m1.reenter_select = 3;
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_one, 1u));
        LNV_CHECK_EQ_INT(m1.live_subs, 0);
        LNV_CHECK_EQ_INT(m2.live_subs, 1);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 3);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &si));
        LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, "M3") == 0);
        pro_fx_destroy_(&f);
        LNV_CHECK_EQ_INT(m2.live_subs, 0);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Case C: set_items where m1->unsubscribe destroys the ComboBox. */
    {
        ProFx_ f;
        LnvNode cb = {0u};
        CbSwapModel_ m1;
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);

        memset(&m1, 0, sizeof(m1));
        m1.base.vtbl = &k_cb_swap_vtbl_;
        m1.count = 2u;
        m1.ui = f.ui;
        m1.cb = cb;

        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m1.base, cb_swap_fmt_, NULL));
        m1.reenter_destroy = true;
        LNV_CHECK_EQ_INT(lnv_combo_box_set_items(f.ui, cb, k_one, 1u), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_EQ_INT(m1.live_subs, 0);
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Case D: set_model(m2) where m2->subscribe switches to static items (3 items). */
    {
        ProFx_ f;
        LnvNode cb = {0u};
        CbSwapModel_ m1, m2;
        LnvSemanticInfo si = lnv_semantic_info_init();
        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);

        memset(&m1, 0, sizeof(m1));
        memset(&m2, 0, sizeof(m2));
        m1.base.vtbl = &k_cb_swap_vtbl_;
        m2.base.vtbl = &k_cb_swap_vtbl_;
        m1.count = 4u;
        m2.count = 5u;
        m2.ui = f.ui;
        m2.cb = cb;
        m2.on_subscribe = true;
        m2.reenter_items = k_three;
        m2.reenter_item_count = 3u;
        m2.reenter_select = 1;

        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m1.base, cb_swap_fmt_, NULL));
        LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m2.base, cb_swap_fmt_, NULL));
        LNV_CHECK_EQ_INT(m1.live_subs, 0);
        LNV_CHECK_EQ_INT(m2.live_subs, 0);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX), 1);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &si));
        LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, "beta") == 0);
        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }

    /* Case E: set_items(3), or set_model(m3), where m1->unsubscribe tries m2, which fails: the outer call goes on. */
    {
        int with_model;
        for (with_model = 0; with_model < 2; ++with_model) {
            ProFx_ f;
            LnvNode cb = {0u};
            CbSwapModel_ m1, m2, m3;
            LnvSemanticInfo si = lnv_semantic_info_init();
            LNV_REQUIRE(pro_fx_init_(&f));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
            pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);
            memset(&m1, 0, sizeof(m1));
            memset(&m2, 0, sizeof(m2));
            memset(&m3, 0, sizeof(m3));
            m1.base.vtbl = m2.base.vtbl = m3.base.vtbl = &k_cb_swap_vtbl_;
            m1.count = m2.count = m3.count = 4u;
            m1.ui = f.ui;
            m1.cb = cb;
            LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m1.base, cb_swap_fmt_, NULL));
            m1.reenter_model = &m2.base;
            m1.reenter_fmt = cb_swap_fmt_;
            m1.reenter_select = -1;
            m2.refuse = true;
            if (with_model) LNV_CHECK_OK(lnv_combo_box_set_model(f.ui, cb, &m3.base, cb_swap_fmt_, NULL));
            else LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_three, 3u));
            LNV_CHECK(!m2.refuse);
            LNV_CHECK_EQ_INT(m1.live_subs, 0);
            LNV_CHECK_EQ_INT(m2.live_subs, 0);
            LNV_CHECK_EQ_INT(m3.live_subs, with_model);
            LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 2));
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(cb), &si));
            LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, with_model ? "M2" : "gamma") == 0);
            pro_fx_destroy_(&f);
            LNV_CHECK_EQ_INT(m3.live_subs, 0);
            LNV_CHECK(f.stats.live_allocs == 0);
        }
    }
}

typedef struct CbDenyOpenModel_ {
    LnvModel base;
    LnvUi *ui;
    LnvNode cb;
    bool open;
    bool deny;
} CbDenyOpenModel_;

static LnvResult cb_deny_open_get_(LnvModel *m, const char *path, LnvValue *out)
{
    const CbDenyOpenModel_ *dm = (const CbDenyOpenModel_ *)m;
    LNV_UNUSED(path);
    *out = lnv_value_bool(dm->open);
    return LNV_OK;
}

static LnvResult cb_deny_open_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    CbDenyOpenModel_ *dm = (CbDenyOpenModel_ *)m;
    LNV_UNUSED(path);
    dm->open = val->u.b;
    if (dm->deny && dm->open) {
        dm->deny = false;
        LNV_CHECK_OK(lnv_node_set_bool(dm->ui, dm->cb, LNV_PROP_OPEN, false));
    }
    return LNV_OK;
}

static LnvResult cb_deny_open_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *tok)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *tok = 1u;
    return LNV_OK;
}

static void cb_deny_open_unsub_(LnvModel *m, uint64_t tok)
{
    LNV_UNUSED(m);
    LNV_UNUSED(tok);
}

static const LnvModelVtbl k_cb_deny_open_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    cb_deny_open_get_, cb_deny_open_set_, cb_deny_open_sub_, cb_deny_open_unsub_
};

typedef struct CbExpSpy_ {
    uint32_t expanded_added;
    bool last_expanded;
} CbExpSpy_;

static void cb_watch_expanded_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    CbExpSpy_ *s = (CbExpSpy_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind != LNV_SEM_EVENT_STATE_CHANGED) continue;
        if ((events[i].new_states & LNV_SEM_STATE_EXPANDED) != 0u) {
            s->expanded_added++;
            s->last_expanded = true;
        } else if ((events[i].old_states & LNV_SEM_STATE_EXPANDED) != 0u) {
            s->last_expanded = false;
        }
    }
}

/* KI-1299: standalone ComboBox with two-way open binding denying open=true must not emit EXPANDED. */
static void test_pro_combo_box_open_denied_by_model(void)
{
    static const char *const k_items[] = {"One", "Two"};
    ProFx_ f;
    LnvNode cb = {0u};
    CbDenyOpenModel_ dm;
    CbExpSpy_ spy;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvValue v;
    memset(&dm, 0, sizeof(dm));
    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 2u));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);

    dm.base.vtbl = &k_cb_deny_open_vtbl_;
    dm.ui = f.ui;
    dm.cb = cb;
    bd.model = &dm.base;
    bd.path = "open";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(f.ui, cb, LNV_PROP_OPEN, &bd, NULL));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_ENABLED, false));
    pro_step_frame_(f.ui, 300.0f, 200.0f, 1500000LL);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, cb_watch_expanded_, &spy));

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, cb, LNV_FOCUS_TAB));
    dm.deny = true;
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    pro_step_frame_(f.ui, 300.0f, 200.0f, 2000000LL);
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f.ui, cb, LNV_PROP_OPEN, &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
    LNV_CHECK_EQ_INT(f.ui->popups.count, 0u);
    LNV_CHECK_EQ_INT(spy.expanded_added, 0u);
    LNV_CHECK(!spy.last_expanded);

    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, NULL, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-1301: LNV_PROP_OPEN=true failure must set ui->prop_refused so property rolls back to false. */
static void test_pro_combo_box_open_prop_refused_on_failure(void)
{
    static const char *const k_items[] = {"One", "Two"};

    /* 1. Missing Panel/Text registration -> LNV_ERR_UNSUPPORTED, then succeeds after registration. */
    {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode cb = {0u};
        LnvValue v;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_combo_box(ui) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_combo_box_set_items(ui, cb, k_items, 2u));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), cb));
        pro_step_frame_(ui, 300.0f, 200.0f, 1000000LL);

        LNV_CHECK_EQ_INT(lnv_node_set_bool(ui, cb, LNV_PROP_OPEN, true), LNV_ERR_UNSUPPORTED);
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_node_get(ui, cb, LNV_PROP_OPEN, &v));
        LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
        LNV_CHECK_EQ_INT(ui->popups.count, 0u);

        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC));
        LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_OPEN, true));
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_node_get(ui, cb, LNV_PROP_OPEN, &v));
        LNV_CHECK(v.type == LNV_VALUE_BOOL && v.u.b);
        LNV_CHECK_EQ_INT(ui->popups.count, 1u);

        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }

    /* 2. OOM while opening via LNV_PROP_OPEN -> error + rollback, then succeeds once memory returns. */
    {
        int64_t step;
        uint32_t oom_hits = 0u;
        for (step = 0; step < 32; ++step) {
            ProFx_ f;
            LnvNode cb = {0u};
            LnvResult r;
            LnvValue v;
            LNV_REQUIRE(pro_fx_init_(&f));
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
            LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_items, 2u));
            LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
            pro_step_frame_(f.ui, 300.0f, 200.0f, 1000000LL);

            f.stats.fail_after = step;
            r = lnv_node_set_bool(f.ui, cb, LNV_PROP_OPEN, true);
            f.stats.fail_after = -1;
            if (r == LNV_ERR_OUT_OF_MEMORY) {
                oom_hits++;
                memset(&v, 0, sizeof(v));
                LNV_CHECK_OK(lnv_node_get(f.ui, cb, LNV_PROP_OPEN, &v));
                LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
                LNV_CHECK_EQ_INT(f.ui->popups.count, 0u);
                /* Retry without clearing first: must now succeed. */
                LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_OPEN, true));
                LNV_CHECK_EQ_INT(f.ui->popups.count, 1u);
            } else {
                LNV_CHECK_OK(r);
                LNV_CHECK_EQ_INT(f.ui->popups.count, 1u);
            }
            pro_fx_destroy_(&f);
            LNV_CHECK(f.stats.live_allocs == 0);
        }
        LNV_CHECK(oom_hits > 0u);
    }
}

/* KI-1306: ComboBox row_ctxs must reuse slots of rows destroyed by ListView instead of growing linearly. */
static void test_pro_combo_box_row_ctxs_reuse_dead_slots(void)
{
    enum { N_ITEMS = 100 };
    char bufs[N_ITEMS][16];
    const char *items[N_ITEMS];
    ProFx_ f;
    LnvNode cb = {0u};
    uint32_t i, round;
    int64_t ts = 1000000LL;
    uint64_t allocs_after_warmup = 0u;

    for (i = 0u; i < N_ITEMS; ++i) {
        (void)snprintf(bufs[i], sizeof(bufs[i]), "Item %03u", (unsigned)i);
        items[i] = bufs[i];
    }

    LNV_REQUIRE(pro_fx_init_(&f));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, items, N_ITEMS));
    /* > 64 visible rows so shrinking to 1 overflows ListView's 64-item recycle pool and destroys surplus rows. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(3200.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
    pro_step_frame_(f.ui, 400.0f, 3600.0f, ts);
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
    pro_step_frame_(f.ui, 400.0f, 3600.0f, ts += LNV_NS_PER_MS);

    for (round = 0u; round < 10u; ++round) {
        /* Shrinking maxDropdownHeight (without model reset) hits ListView's 64-item recycle cap and destroys surplus rows. */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(40.0f)));
        pro_step_frame_(f.ui, 400.0f, 3600.0f, ts += LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, cb, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(3200.0f)));
        pro_step_frame_(f.ui, 400.0f, 3600.0f, ts += LNV_NS_PER_MS);
        if (round == 1u) {
            allocs_after_warmup = (uint64_t)f.stats.live_allocs;
        }
    }

    LNV_CHECK_EQ_U64((uint64_t)f.stats.live_allocs, allocs_after_warmup);
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-1307: OOM while selecting an item in an editable ComboBox must keep selectedIndex and text atomic. */
static void test_pro_combo_box_editable_select_oom_atomic(void)
{
    char long_item[257];
    const char *items[2];
    int64_t step;
    uint32_t saw_rollback = 0u, saw_success = 0u;

    memset(long_item, 'B', 256u);
    long_item[256] = '\0';
    items[0] = "a";
    items[1] = long_item;

    for (step = 0; step < 20; ++step) {
        ProFx_ f;
        LnvNode cb = {0u}, tf;
        LnvEvent ev;
        LnvValue tv;
        int32_t idx;
        const char *txt;
        int64_t ts = 1000000LL;

        LNV_REQUIRE(pro_fx_init_(&f));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, items, 2u));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 0));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        pro_step_frame_(f.ui, 300.0f, 200.0f, ts);
        tf = lnv_node_first_child(f.ui, cb);
        LNV_REQUIRE(tf.id != 0u);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, cb, true));
        pro_step_frame_(f.ui, 300.0f, 200.0f, ts += LNV_NS_PER_MS);

        /* Highlight item 1 before injecting OOM so Return triggers lnv_wcb_commit_selection_and_text_. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.u.key.key = LNV_KEY_DOWN;
        ev.timestamp_ns = ts += LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 300.0f, 200.0f, ts += LNV_NS_PER_MS);

        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.u.key.key = LNV_KEY_RETURN;
        ev.timestamp_ns = ts += LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));

        f.stats.fail_after = step;
        {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            fi.width = 300.0f;
            fi.height = 200.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = ts += LNV_NS_PER_MS;
            (void)lnv_ui_begin_frame(f.ui, &fi);
            (void)lnv_ui_update(f.ui);
        }
        f.stats.fail_after = -1;

        idx = lnv_node_get_int(f.ui, cb, LNV_PROP_SELECTED_INDEX);
        memset(&tv, 0, sizeof(tv));
        LNV_CHECK_OK(lnv_node_get(f.ui, cb, LNV_PROP_TEXT, &tv));
        txt = (tv.type == LNV_VALUE_STRING && tv.u.str.ptr != NULL) ? tv.u.str.ptr : "";
        if (idx == 0) {
            LNV_CHECK(strcmp(txt, "a") == 0);
            saw_rollback++;
        } else {
            LNV_CHECK_EQ_INT(idx, 1);
            LNV_CHECK(strcmp(txt, long_item) == 0);
            saw_success++;
        }

        pro_fx_destroy_(&f);
        LNV_CHECK(f.stats.live_allocs == 0);
    }
    LNV_CHECK(saw_rollback > 0u);
    LNV_CHECK(saw_success > 0u);
}

static void tv_sel_none_count_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    (void)ui;
    (void)ev;
    (*cnt)++;
}

/* KI-2133: TreeView with selectionMode = none must not select rows or emit onSelectionChange
 * on pointer click, keyboard navigation, or semantics SELECT, while still focusing and expanding. */
static void test_pro_tree_view_selection_mode_none(void)
{
    ProFx_ f;
    LnvNode tv;
    TestTree100k_ model;
    LnvTreeViewDelegate del;
    LnvRect wb;
    LnvEvent ev;
    uint32_t sel_events = 0u, total = 99u, vis = 0u;
    uint64_t ids[4];
    int64_t ts = 0;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_NONE));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_SELECTION_CHANGE, 0u, tv_sel_none_count_cb_, &sel_events, NULL));

    memset(&model, 0, sizeof(model));
    model.base.vtbl = &tt100k_vtbl_;
    model.top_count = 4u;
    model.children_per_top = 2u;
    del = lnv_tree_view_delegate_default();
    del.create_item = tt100k_create_item_;
    del.bind_item = tt100k_bind_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &model.base));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    wb = lnv_node_window_bounds(f.ui, tv);

    /* 1. Clicking row body must not select or fire onSelectionChange. */
    pro_push_click_(f.ui, wb.x + 100.0f, wb.y + 14.0f, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
    LNV_CHECK_EQ_U64(total, 0u);
    LNV_CHECK_EQ_U64(sel_events, 0u);

    /* 2. Clicking disclosure arrow expands row without selecting. */
    pro_push_click_(f.ui, wb.x + 12.0f, wb.y + 14.0f, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
    LNV_CHECK_EQ_U64(vis, 6u);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
    LNV_CHECK_EQ_U64(total, 0u);
    LNV_CHECK_EQ_U64(sel_events, 0u);

    /* 3. Keyboard navigation (DOWN, RIGHT to child, LEFT to parent) moves focus without selecting. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.u.key.key = LNV_KEY_DOWN;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.u.key.key = LNV_KEY_LEFT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
    LNV_CHECK_EQ_U64(total, 0u);
    LNV_CHECK_EQ_U64(sel_events, 0u);

    /* 4. Semantics SELECT is unsupported and CLICK does not select when selectionMode == none. */
    {
        LnvSemanticId sid;
        memset(&sid, 0, sizeof(sid));
        sid.node = tv;
        sid.sub_id = 1u;
        LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(f.ui, sid, LNV_SEM_ACTION_SELECT, NULL), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
        LNV_CHECK_EQ_U64(total, 0u);
    }

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-2134: Under RTL, TreeView swaps Left/Right keys so Left expands / enters first child
 * and Right collapses / moves to parent, matching the mirrored chevron. */
static void test_pro_tree_view_rtl_keys(void)
{
    ProFx_ f;
    LnvNode tv;
    TestTree100k_ model;
    LnvTreeViewDelegate del;
    LnvEvent ev;
    uint32_t vis = 0u, total = 0u;
    uint64_t ids[4];
    uint64_t child_id = 0ull;
    int64_t ts = 0;

    LNV_REQUIRE(pro_fx_init_host_text_(&f, NULL, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, f.root, tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_DIRECTION, 2u)); /* RTL */

    memset(&model, 0, sizeof(model));
    model.base.vtbl = &tt100k_vtbl_;
    model.top_count = 4u;
    model.children_per_top = 2u;
    del = lnv_tree_view_delegate_default();
    del.create_item = tt100k_create_item_;
    del.bind_item = tt100k_bind_item_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &model.base));
    LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 1ull, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);

    /* Right on collapsed item must NOT expand under RTL. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
    LNV_CHECK_EQ_U64(vis, 4u);

    /* Left expands item 1 under RTL (4 -> 6 visible). */
    ev.u.key.key = LNV_KEY_LEFT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
    LNV_CHECK_EQ_U64(vis, 6u);
    LNV_CHECK_OK(lnv_tree_view_get_visible_node(f.ui, tv, 1u, &child_id, NULL));

    /* Left again enters first child under RTL. */
    ev.u.key.key = LNV_KEY_LEFT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_EQ_U64(ids[0], child_id);

    /* Right on leaf child returns to parent (id=1). */
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_EQ_U64(ids[0], 1ull);

    /* Right again collapses item 1 (6 -> 4 visible). */
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    rt_step_(f.ui, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_tree_view_visible_count(f.ui, tv, &vis));
    LNV_CHECK_EQ_U64(vis, 4u);

    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct ImeCaretSpy_ {
    bool enabled;
    LnvRect rect;
    uint32_t calls;
    const char *clip;
} ImeCaretSpy_;

static LnvResult ime_spy_set_text_input_(void *user, bool enabled, LnvRect rect)
{
    ImeCaretSpy_ *s = (ImeCaretSpy_ *)user;
    if (s != NULL) {
        s->enabled = enabled;
        s->rect = rect;
        s->calls++;
    }
    return LNV_OK;
}

static LnvResult ime_spy_get_clipboard_(void *user, LnvStrBuf *out)
{
    ImeCaretSpy_ *s = (ImeCaretSpy_ *)user;
    if (s == NULL || s->clip == NULL) return LNV_ERR_NOT_FOUND;
    return lnv_strbuf_append_cstr(out, s->clip);
}

/* KI-2163: IME caret rect must reflect the updated layout immediately after typing, pasting, preedit+selection,
 * and TextArea paste / lnv_text_area_set_selection, without stale-layout grapheme boundary warnings. */
static void test_pro_ime_caret_updates_after_edits(void)
{
    ProFx_ f;
    ImeCaretSpy_ ime;
    LnvUiHostServices host;
    LnvNode tf = {0u}, ta = {0u};
    LnvEvent ev;
    LnvTextRange sel;
    float x_before, x_typed, x_truth, x_pasted, x_ta_before, x_ta_pasted;
    uint32_t calls_before;
    int64_t ts = 1000000LL;

    memset(&ime, 0, sizeof(ime));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &ime;
    host.set_text_input = ime_spy_set_text_input_;
    host.get_clipboard_text = ime_spy_get_clipboard_;
    LNV_REQUIRE(pro_fx_init_host_text_(&f, &host, true));
    if (f.te == NULL) {
        pro_fx_destroy_(&f);
        return;
    }

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(34.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "ab"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, ta, LNV_PROP_TEXT, "ab"));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts);

    /* 1. TextField: typing advances IME caret immediately to the freshly shaped caret position. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_POINTER));
    sel.start_byte = 2u;
    sel.end_byte = 2u;
    LNV_CHECK_OK(lnv_text_field_set_selection(f.ui, tf, sel));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_before = ime.rect.x;

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.text.text = "WWWW";
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_typed = ime.rect.x;

    /* Move Left then Right to query ground-truth caret X on the laid-out text. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.key.key = LNV_KEY_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_truth = ime.rect.x;
    LNV_CHECK(x_truth > x_before + 10.0f);
    LNV_CHECK_NEAR(x_typed, x_truth, 0.5f);

    /* 2. TextField: pasting advances IME caret immediately to the freshly shaped position. */
    ime.clip = "MMMM";
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.key.key = (LnvKey)'v';
    ev.u.key.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_pasted = ime.rect.x;
    ev.u.key.key = LNV_KEY_LEFT;
    ev.u.key.mods = 0u;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_truth = ime.rect.x;
    LNV_CHECK(x_truth > x_typed + 10.0f);
    LNV_CHECK_NEAR(x_pasted, x_truth, 0.5f);

    /* 3. TextField: active preedit cleared by lnv_text_field_set_selection reports caret without stale preedit. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "ab"));
    sel.start_byte = 0u;
    sel.end_byte = 0u;
    LNV_CHECK_OK(lnv_text_field_set_selection(f.ui, tf, sel));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.editing.text = "WWWWWW";
    ev.u.editing.cursor = 6;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    sel.start_byte = 2u;
    sel.end_byte = 2u;
    LNV_CHECK_OK(lnv_text_field_set_selection(f.ui, tf, sel));
    LNV_CHECK_NEAR(ime.rect.x, x_before, 0.5f);

    /* 4. TextField: replacing emoji with ASCII so caret lands inside old emoji bytes computes fresh X. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "a\xF0\x9F\x98\x80"));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    sel.start_byte = 0u;
    sel.end_byte = 5u;
    LNV_CHECK_OK(lnv_text_field_set_selection(f.ui, tf, sel));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.text.text = "abc";
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_typed = ime.rect.x;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.key.key = LNV_KEY_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.u.key.key = LNV_KEY_RIGHT;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(x_typed, ime.rect.x, 0.5f);

    /* 5. TextArea: paste and lnv_text_area_set_selection both report updated IME caret rects. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_POINTER));
    sel.start_byte = 2u;
    sel.end_byte = 2u;
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, sel));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    x_ta_before = ime.rect.x;
    calls_before = ime.calls;

    ime.clip = "WWWW";
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
    ev.u.key.key = (LnvKey)'v';
    ev.u.key.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
    LNV_CHECK(ime.calls > calls_before);
    x_ta_pasted = ime.rect.x;
    LNV_CHECK(x_ta_pasted > x_ta_before + 10.0f);

    calls_before = ime.calls;
    sel.start_byte = 0u;
    sel.end_byte = 2u;
    LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, sel));
    LNV_CHECK(ime.calls > calls_before);
    LNV_CHECK_NEAR(ime.rect.x, x_ta_before, 0.5f);

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

typedef struct Ki2108Answer_ {
    LnvModel model;
    LnvUi *ui;
    LnvNode node;
    LnvPropId prop;
    LnvValue cur;
    LnvValue reply;
    bool reply_once;
    uint32_t sets;
} Ki2108Answer_;

static LnvResult ki2108_get_(LnvModel *m, const char *path, LnvValue *out)
{
    const Ki2108Answer_ *a = (const Ki2108Answer_ *)(void *)m;
    LNV_UNUSED(path);
    *out = a->cur;
    return LNV_OK;
}

static LnvResult ki2108_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    Ki2108Answer_ *a = (Ki2108Answer_ *)(void *)m;
    LNV_UNUSED(path);
    a->sets++;
    if (a->reply_once) {
        a->reply_once = false;
        a->cur = a->reply;
        LNV_CHECK_OK(lnv_node_set(a->ui, a->node, a->prop, &a->reply));
    } else {
        a->cur = *val;
    }
    return LNV_OK;
}

static LnvResult ki2108_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_tok = 1u;
    return LNV_OK;
}

static void ki2108_unsub_(LnvModel *m, uint64_t tok)
{
    LNV_UNUSED(m);
    LNV_UNUSED(tok);
}

static const LnvModelVtbl ki2108_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl), ki2108_get_, ki2108_set_, ki2108_sub_, ki2108_unsub_
};

/* KI-2108: two-way model->set immediately writing back a corrected value must not be swallowed by
 * internal write-guard flags in SpinBox, TextField, TextArea, ComboBox, RichText, or ListView. */
static void test_pro_model_answers_at_once_widgets(void)
{
    static const char *const k_cb_items[] = {"Alpha", "Beta", "Gamma"};
    ProFx_ f;
    LnvBindingDesc bd = lnv_binding_desc_default();
    int64_t ts = 1000000LL;
    LNV_REQUIRE(pro_fx_init_(&f));

    /* 1. SpinBox: user types 7 + Enter, model immediately writes back 5. */
    {
        LnvNode sb = {0u};
        Ki2108Answer_ a;
        LnvEvent ev;
        double got_v = 0.0;
        LnvValue pv;
        memset(&a, 0, sizeof(a));
        a.model.vtbl = &ki2108_vtbl_;
        a.ui = f.ui;
        a.prop = LNV_PROP_VALUE;
        a.cur = lnv_value_float(2.0f);
        a.reply = lnv_value_float(5.0f);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SPIN_BOX, &sb) == LNV_OK);
        a.node = sb;
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, sb));
        bd.model = &a.model;
        bd.path = "v";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, sb, LNV_PROP_VALUE, &bd, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, sb, LNV_FOCUS_TAB));
        a.reply_once = true;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_INPUT;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.text.text = "7";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.key.key = LNV_KEY_RETURN;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_spin_box_get_value(f.ui, sb, &got_v));
        LNV_CHECK_NEAR(got_v, 5.0, 1e-4);
        memset(&pv, 0, sizeof(pv));
        LNV_CHECK_OK(lnv_node_get(f.ui, sb, LNV_PROP_VALUE, &pv));
        LNV_CHECK_NEAR(pv.u.f, 5.0f, 1e-4f);
        lnv_node_destroy(f.ui, sb);
    }

    /* 2. TextField: user types "def" onto "abc", model immediately writes back shorter "OK". */
    {
        LnvNode tf = {0u};
        Ki2108Answer_ a;
        LnvEvent ev;
        LnvTextRange sel;
        LnvValue pv;
        memset(&a, 0, sizeof(a));
        a.model.vtbl = &ki2108_vtbl_;
        a.ui = f.ui;
        a.prop = LNV_PROP_TEXT;
        a.cur = lnv_value_string("abc", 3u);
        a.reply = lnv_value_string("OK", 2u);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
        a.node = tf;
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tf));
        bd.model = &a.model;
        bd.path = "t";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, tf, LNV_PROP_TEXT, &bd, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tf, LNV_FOCUS_POINTER));
        sel.start_byte = 3u;
        sel.end_byte = 3u;
        LNV_CHECK_OK(lnv_text_field_set_selection(f.ui, tf, sel));
        a.reply_once = true;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_INPUT;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.text.text = "def";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        memset(&pv, 0, sizeof(pv));
        LNV_CHECK_OK(lnv_node_get(f.ui, tf, LNV_PROP_TEXT, &pv));
        LNV_CHECK(pv.type == LNV_VALUE_STRING && strcmp(pv.u.str.ptr, "OK") == 0);
        LNV_CHECK_OK(lnv_text_field_get_selection(f.ui, tf, &sel));
        LNV_CHECK(sel.start_byte <= 2u && sel.end_byte <= 2u);
        /* Undo must be cleared by the external model override, not resurrect "abc". */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.key.key = (LnvKey)'z';
        ev.u.key.mods = LNV_MOD_PRIMARY;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_get(f.ui, tf, LNV_PROP_TEXT, &pv));
        LNV_CHECK(pv.type == LNV_VALUE_STRING && strcmp(pv.u.str.ptr, "OK") == 0);
        lnv_node_destroy(f.ui, tf);
    }

    /* 3. TextArea: user types "def" onto "abc", model immediately writes back "OK". */
    {
        LnvNode ta = {0u};
        Ki2108Answer_ a;
        LnvEvent ev;
        LnvTextRange sel;
        char buf[32];
        size_t got_len = 0u;
        memset(&a, 0, sizeof(a));
        a.model.vtbl = &ki2108_vtbl_;
        a.ui = f.ui;
        a.prop = LNV_PROP_TEXT;
        a.cur = lnv_value_string("abc", 3u);
        a.reply = lnv_value_string("OK", 2u);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
        a.node = ta;
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, ta));
        bd.model = &a.model;
        bd.path = "ta";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, ta, LNV_PROP_TEXT, &bd, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, ta, LNV_FOCUS_POINTER));
        sel.start_byte = 3u;
        sel.end_byte = 3u;
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, ta, sel));
        a.reply_once = true;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_INPUT;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.text.text = "def";
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        memset(buf, 0, sizeof(buf));
        LNV_CHECK_OK(lnv_text_area_get_text(f.ui, ta, 0u, buf, sizeof(buf), &got_len));
        LNV_CHECK_EQ_U64(got_len, 2u);
        LNV_CHECK(strcmp(buf, "OK") == 0);
        lnv_node_destroy(f.ui, ta);
    }

    /* 4. ComboBox: selecting item 1, model immediately writes back index 2. */
    {
        LnvNode cb = {0u};
        Ki2108Answer_ a;
        LnvValue pv;
        memset(&a, 0, sizeof(a));
        a.model.vtbl = &ki2108_vtbl_;
        a.ui = f.ui;
        a.prop = LNV_PROP_SELECTED_INDEX;
        a.cur = lnv_value_int(0);
        a.reply = lnv_value_int(2);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
        a.node = cb;
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, cb, k_cb_items, 3u));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, cb));
        bd.model = &a.model;
        bd.path = "idx";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, cb, LNV_PROP_SELECTED_INDEX, &bd, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        a.reply_once = true;
        LNV_CHECK_OK(lnv_node_set_int(f.ui, cb, LNV_PROP_SELECTED_INDEX, 1));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        memset(&pv, 0, sizeof(pv));
        LNV_CHECK_OK(lnv_node_get(f.ui, cb, LNV_PROP_SELECTED_INDEX, &pv));
        LNV_CHECK_EQ_INT(pv.u.i, 2);
        lnv_node_destroy(f.ui, cb);
    }

    /* 5. ListView: scrolling to index 10 (y=200), two-way model on scrollOffset immediately writes back y=20. */
    {
        LnvNode lv = {0u};
        ScanListModel_ lm;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        Ki2108Answer_ a;
        LnvValue pv;
        LnvEvent wev;
        memset(&lm, 0, sizeof(lm));
        lm.base.vtbl = &g_scan_list_vtbl_;
        lm.count = 40u;
        del.create_item = scan_create_text_item_;
        del.bind_item = scan_bind_list_item_;
        memset(&a, 0, sizeof(a));
        a.model.vtbl = &ki2108_vtbl_;
        a.ui = f.ui;
        a.prop = LNV_PROP_SCROLL_OFFSET;
        a.cur.type = LNV_VALUE_POINT;
        a.cur.u.vec2 = lnv_vec2(0.0f, 0.0f);
        a.reply.type = LNV_VALUE_POINT;
        a.reply.u.vec2 = lnv_vec2(0.0f, 20.0f);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        a.node = lv;
        LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, lv, LNV_PROP_SMOOTH_SCROLL, false));
        LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, &lm.base));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, lv));
        bd.model = &a.model;
        bd.path = "off";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, lv, LNV_PROP_SCROLL_OFFSET, &bd, NULL));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        a.reply_once = true;
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(f.ui, lv, 10u, LNV_LIST_SCROLL_START, false));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        /* A tiny wheel notch down must scroll from 20 (model reply), not from 200 (ignored reply). */
        memset(&wev, 0, sizeof(wev));
        wev.type = LNV_EVENT_POINTER_WHEEL;
        wev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        wev.u.pointer.x = 50.0f;
        wev.u.pointer.y = 50.0f;
        wev.u.pointer.wheel_y = -0.25f;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &wev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        memset(&pv, 0, sizeof(pv));
        LNV_CHECK_OK(lnv_node_get(f.ui, lv, LNV_PROP_SCROLL_OFFSET, &pv));
        LNV_CHECK(pv.type == LNV_VALUE_POINT && pv.u.vec2.y < 100.0f);
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, NULL));
        lnv_node_destroy(f.ui, lv);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-2069: with no row selected, Down selects row 0 and PageDown selects row (page - 1) on TableView and TreeView. */
static void test_pro_table_tree_first_key_from_unselected(void)
{
    ProFx_ f;
    LnvEvent ev;
    int64_t ts = 1000000LL;
    LNV_REQUIRE(pro_fx_init_(&f));

    /* 1. TableView: 30 rows, rowHeight=20, no header, height=120 -> 6 rows per page. */
    {
        LnvNode tbl = {0u};
        ScanListModel_ lm;
        LnvTableCellDelegate cdel = lnv_table_cell_delegate_default();
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        uint32_t sel[4], got = 0u;
        memset(&lm, 0, sizeof(lm));
        lm.base.vtbl = &g_scan_list_vtbl_;
        lm.count = 30u;
        cdel.create_cell = scan_create_tbl_cell_;
        cdel.bind_cell = scan_bind_tbl_cell_;
        col.column_id = 1u;
        col.title_utf8 = "A";
        col.width_dip = 160.0f;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TABLE_VIEW, &tbl) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tbl, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, tbl, LNV_PROP_SHOW_HEADER, false));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, tbl, LNV_PROP_ROW_HEIGHT, 20.0f));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, tbl, LNV_PROP_FOCUSABLE, true));
        LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, tbl, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, tbl, &cdel));
        LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, &lm.base));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tbl));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tbl, LNV_FOCUS_TAB));

        /* Down with no selection -> row 0. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.key.key = LNV_KEY_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tbl, sel, 4u, &got));
        LNV_CHECK_EQ_U64(got, 1u);
        LNV_CHECK_EQ_U64(sel[0], 0u);

        /* Clear selection, PageDown -> row 5 (6th row, not 7th). */
        LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, tbl, LNV_LIST_NO_INDEX, true));
        ev.u.key.key = LNV_KEY_PAGEDOWN;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(f.ui, tbl, sel, 4u, &got));
        LNV_CHECK_EQ_U64(got, 1u);
        LNV_CHECK_EQ_U64(sel[0], 5u);

        LNV_CHECK_OK(lnv_table_view_set_model(f.ui, tbl, NULL));
        lnv_node_destroy(f.ui, tbl);
    }

    /* 2. TreeView: 30 root rows, itemExtent=20, height=140 -> 7 rows per page. */
    {
        LnvNode tv = {0u};
        ScanTreeModel_ tm;
        LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
        uint64_t ids[4], want0 = 0ull, want6 = 0ull;
        uint32_t total = 0u;
        memset(&tm, 0, sizeof(tm));
        tm.base.vtbl = &g_scan_tree_vtbl_;
        tm.root_count = 30u;
        tdel.create_item = scan_create_text_item_;
        tdel.bind_item = scan_bind_tree_item_;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, tv, LNV_PROP_ITEM_EXTENT, 20.0f));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, tv, LNV_PROP_FOCUSABLE, true));
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, tv, &tdel));
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, &tm.base));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.root, tv));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_get_visible_node(f.ui, tv, 0u, &want0, NULL));
        LNV_CHECK_OK(lnv_tree_view_get_visible_node(f.ui, tv, 6u, &want6, NULL));
        LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_TAB));

        /* Down with no selection -> row 0. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        ev.u.key.key = LNV_KEY_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
        LNV_CHECK_EQ_U64(total, 1u);
        LNV_CHECK_EQ_U64(ids[0], want0);

        /* Clear selection, PageDown -> row 6 (7th row, not 8th). */
        LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, tv, 0ull, true));
        ev.u.key.key = LNV_KEY_PAGEDOWN;
        ev.timestamp_ns = ts += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_tree_view_get_selected(f.ui, tv, ids, 4u, &total));
        LNV_CHECK_EQ_U64(total, 1u);
        LNV_CHECK_EQ_U64(ids[0], want6);

        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, tv, NULL));
        lnv_node_destroy(f.ui, tv);
    }

    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-2084: rows scrolled into ListView padding remain materialized even when overscan < padding. */
static void test_pro_list_view_padding_visible_with_small_overscan(void)
{
    ProFx_ f;
    LnvNode lv = {0u}, ch;
    ScanListModel_ lm;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvValue vpad, voff;
    bool has_row2 = false, has_bottom_pad_row = false;
    int64_t ts = 1000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 40u;
    del.create_item = scan_create_text_item_;
    del.bind_item = scan_bind_list_item_;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_OVERSCAN, 1.0f));
    memset(&vpad, 0, sizeof(vpad));
    vpad.type = LNV_VALUE_THICKNESS;
    vpad.u.thickness = lnv_thickness(0.0f, 20.0f, 0.0f, 20.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, lv, LNV_PROP_PADDING, &vpad));
    LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, &lm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, lv));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);

    /* Scroll to y=64: content_rect is [20, 120), row 2 occupies [40, 60) -> local y = 20 + 40 - 64 = -4..16 (16 DIP in top padding),
     * and row 8 occupies [160, 180) -> local y = 20 + 160 - 64 = 116..136 (16 DIP in bottom padding). */
    memset(&voff, 0, sizeof(voff));
    voff.type = LNV_VALUE_POINT;
    voff.u.vec2 = lnv_vec2(0.0f, 64.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, lv, LNV_PROP_SCROLL_OFFSET, &voff));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);

    for (ch = lnv_node_first_child(f.ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(f.ui, ch)) {
        LnvRect b = lnv_node_bounds(f.ui, ch);
        if (b.h <= 0.0f) continue;
        if (b.y <= 0.0f && b.y + b.h >= 14.0f) has_row2 = true;
        if (b.y >= 115.0f && b.y <= 125.0f && b.y + b.h >= 134.0f) has_bottom_pad_row = true;
    }
    LNV_CHECK(has_row2);
    LNV_CHECK(has_bottom_pad_row);

    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

/* KI-2083: selecting many disjoint indices in ListView must scale near-linearly (O(n log n)), not O(n^2). */
static void test_pro_list_view_set_selection_many_disjoint(void)
{
    enum { N_SEL = 25000u };
    ProFx_ f;
    LnvNode lv = {0u};
    ScanListModel_ lm;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t *idx;
    uint32_t i;
    int64_t t0, elapsed_ms;
    int64_t ts = 1000000LL;

    LNV_REQUIRE(pro_fx_init_(&f));
    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_scan_list_vtbl_;
    lm.count = 100000u;
    del.create_item = scan_create_text_item_;
    del.bind_item = scan_bind_list_item_;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, lv, LNV_PROP_SELECTION_MODE, 2u)); /* multiple */
    LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, &lm.base));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.root, lv));
    pro_step_frame_(f.ui, 400.0f, 300.0f, ts += 16 * LNV_NS_PER_MS);

    idx = (uint32_t *)malloc((size_t)N_SEL * sizeof(uint32_t));
    LNV_REQUIRE(idx != NULL);
    for (i = 0u; i < N_SEL; ++i) idx[i] = (N_SEL - 1u - i) * 2u; /* reverse-ordered disjoint even rows */

    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_list_view_set_selection(f.ui, lv, idx, N_SEL));
    elapsed_ms = (lnv_time_now_ns() - t0) / LNV_NS_PER_MS;
    free(idx);

    LNV_CHECK(elapsed_ms < 500);
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(f.ui, lv), (uint64_t)N_SEL);
    LNV_CHECK(lnv_list_view_is_selected(f.ui, lv, 0u));
    LNV_CHECK(!lnv_list_view_is_selected(f.ui, lv, 1u));
    LNV_CHECK(lnv_list_view_is_selected(f.ui, lv, (N_SEL - 1u) * 2u));
    LNV_CHECK(!lnv_list_view_is_selected(f.ui, lv, (N_SEL - 1u) * 2u + 1u));

    /* Contiguous + duplicate input still merges cleanly. */
    {
        static const uint32_t dup_idx[] = {5u, 3u, 4u, 1u, 1u, 2u, 10u};
        LNV_CHECK_OK(lnv_list_view_set_selection(f.ui, lv, dup_idx, 7u));
        LNV_CHECK_EQ_U64(lnv_list_view_selected_count(f.ui, lv), 6u);
        LNV_CHECK(lnv_list_view_is_selected(f.ui, lv, 1u));
        LNV_CHECK(lnv_list_view_is_selected(f.ui, lv, 5u));
        LNV_CHECK(!lnv_list_view_is_selected(f.ui, lv, 6u));
        LNV_CHECK(lnv_list_view_is_selected(f.ui, lv, 10u));
    }

    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, NULL));
    pro_fx_destroy_(&f);
    LNV_CHECK(f.stats.live_allocs == 0);
}

LNV_TEST_SUITE(ui_widgets_pro) = {
    {"ui.pro.text_area_edit_undo_utf8", test_pro_text_area_edit_undo_utf8},
    {"ui.pro.semantic_text_queries_and_password", test_pro_semantic_text_queries_and_password},
    {"ui.pro.text_area_undo_over_budget_clears_history", test_pro_text_area_undo_over_budget_clears_history},
    {"ui.pro.text_area_oom_atomic_rollback", test_pro_text_area_oom_atomic_rollback},
    {"ui.pro.text_area_gap_buffer_16mib", test_pro_text_area_gap_buffer_16mib},
    {"ui.pro.combo_box_items_model_popup", test_pro_combo_box_items_model_popup},
    {"ui.pro.combo_box_selection_before_items", test_pro_combo_box_selection_before_items},
    {"ui.pro.combo_box_text_and_late_items", test_pro_combo_box_text_and_late_items},
    {"ui.pro.combo_box_bound_and_late_items", test_pro_combo_box_bound_and_late_items},
    {"ui.pro.combo_box_bound_and_late_rows", test_pro_combo_box_bound_and_late_rows},
    {"ui.pro.combo_box_set_while_open", test_pro_combo_box_set_while_open},
    {"ui.pro.combo_box_set_while_open_oom", test_pro_combo_box_set_while_open_oom},
    {"ui.pro.combo_box_escape_keeps_the_selection", test_pro_combo_box_escape_keeps_the_selection},
    {"ui.pro.combo_box_formatter_only_reads", test_pro_combo_box_formatter_only_reads},
    {"ui.pro.combo_box_fewer_rows_in_the_formatter", test_pro_combo_box_fewer_rows_in_the_formatter},
    {"ui.pro.combo_box_changed_by_its_model", test_pro_combo_box_changed_by_its_model},
    {"ui.pro.combo_box_return_oom", test_pro_combo_box_return_oom},
    {"ui.pro.combo_box_editable_oom", test_pro_combo_box_editable_oom},
    {"ui.pro.combo_box_popup_looks_like_a_menu", test_pro_combo_box_popup_looks_like_a_menu},
    {"ui.pro.combo_box_editable_while_typing", test_pro_combo_box_editable_while_typing},
    {"ui.pro.combo_box_not_editable_oom", test_pro_combo_box_not_editable_oom},
    {"ui.pro.combo_box_editable_again_on_focus", test_pro_combo_box_editable_again_on_focus},
    {"ui.pro.combo_box_editable_too_deep", test_pro_combo_box_editable_too_deep},
    {"ui.pro.combo_box_names_change", test_pro_combo_box_names_change},
    {"ui.pro.combo_box_destroyed_by_a_new_row", test_pro_combo_box_destroyed_by_a_new_row},
    {"ui.pro.combo_box_items_replaced_by_a_choice", test_pro_combo_box_items_replaced_by_a_choice},
    {"ui.pro.toast_queue_eviction_and_live", test_pro_toast_queue_eviction_and_live},
    {"ui.pro.spin_box_double_precision_and_validation", test_pro_spin_box_double_precision_and_validation},
    {"ui.pro.string_overrides_validation_and_lookup", test_pro_string_overrides_validation_and_lookup},
    {"ui.pro.rich_text_spans_links_selection_and_a11y", test_pro_rich_text_spans_links_selection_and_a11y},
    {"ui.pro.rich_text_inherits_font_and_lang", test_pro_rich_text_inherits_font_and_lang},
    {"ui.pro.rich_text_selection_rfc0045", test_pro_rich_text_selection_rfc0045},
    {"ui.pro.tree_view_100k_expand_collapse_and_cycle_guard", test_pro_tree_view_100k_expand_collapse_and_cycle_guard},
    {"ui.pro.table_view_1m_rows_and_tsan_async_sort", test_pro_table_view_1m_rows_and_tsan_async_sort},
    {"ui.pro.property_grid_reflection_filter_and_edit", test_pro_property_grid_reflection_filter_and_edit},
    {"ui.pro.tree_view_pointer_reentrancy_offset_scroll_rtl", test_pro_tree_view_pointer_reentrancy_offset_scroll_rtl},
    {"ui.pro.spin_box_offset_rtl_pointer_and_semantics", test_pro_spin_box_offset_rtl_pointer_and_semantics},
    {"ui.pro.dock_space_lifecycle_splits_and_atomic_failure", test_pro_dock_space_lifecycle_splits_and_atomic_failure},
    {"ui.pro.dock_space_close_request_reentrancy_and_bubbling_id", test_pro_dock_space_close_request_reentrancy_and_bubbling_id},
    {"ui.pro.dock_space_keyboard_equivalents_and_semantics", test_pro_dock_space_keyboard_equivalents_and_semantics},
    {"ui.pro.dock_space_focus_loss_reentrancy_non_event_stack", test_pro_dock_space_focus_loss_reentrancy_non_event_stack},
    {"ui.pro.dock_space_layout_draw_mutability_guard", test_pro_dock_space_layout_draw_mutability_guard},
    {"ui.pro.dock_space_ui_tree_total_depth_limit", test_pro_dock_space_ui_tree_total_depth_limit},
    {"ui.pro.dock_space_split_focus_shortcuts_nested_splitter_and_close_sem", test_pro_dock_space_split_focus_shortcuts_nested_splitter_and_close_sem},
    {"ui.pro.dock_space_ctrl_tab_cross_group_focus_reentrancy", test_pro_dock_space_ctrl_tab_cross_group_focus_reentrancy},
    {"ui.pro.dock_space_padding_rtl_geometry_and_pointer_hit", test_pro_dock_space_padding_rtl_geometry_and_pointer_hit},
    {"ui.pro.dock_space_layout_json_roundtrip_and_fallback", test_pro_dock_space_layout_json_roundtrip_and_fallback},
    {"ui.pro.dock_space_layout_json_malformed_and_atomic_rollback", test_pro_dock_space_layout_json_malformed_and_atomic_rollback},
    {"ui.pro.dock_space_layout_json_of_before", test_pro_dock_space_layout_json_of_before},
    {"ui.pro.dock_space_layout_json_oom_and_reentrancy", test_pro_dock_space_layout_json_oom_and_reentrancy},
    {"ui.pro.dock_space_layout_json_depth_30_31_32_and_33_reject", test_pro_dock_space_layout_json_depth_30_31_32_and_33_reject},
    {"ui.pro.dock_space_layout_json_preserves_default_center_group", test_pro_dock_space_layout_json_preserves_default_center_group},
    {"ui.pro.dock_space_floating_lifecycle_and_rollback", test_pro_dock_space_floating_lifecycle_and_rollback},
    {"ui.pro.dock_space_floating_bounds_and_effective_size", test_pro_dock_space_floating_bounds_and_effective_size},
    {"ui.pro.dock_space_floating_load_layout_roundtrip_and_rollback", test_pro_dock_space_floating_load_layout_roundtrip_and_rollback},
    {"ui.pro.dock_space_floating_load_reentrant_cap_units_and_ultrawide",
     test_pro_dock_space_floating_load_reentrant_cap_units_and_ultrawide},
    {"ui.pro.t5_08_part3_ellipsis_alignment_rtl_and_dark_textarea", test_pro_t5_08_part3_ellipsis_alignment_rtl_and_dark_textarea},
    {"ui.pro.table_and_tree_bind_reentrancy_and_destroy", test_pro_table_and_tree_bind_reentrancy_and_destroy},
    {"ui.pro.property_grid_hover_full_name_and_desc_hit_bounds", test_pro_property_grid_hover_full_name_and_desc_hit_bounds},
    {"ui.pro.property_grid_auto_fit_and_user_drag", test_pro_property_grid_auto_fit_and_user_drag},
    {"ui.pro.focus_ring_fallback_scrolled_and_deselected", test_pro_focus_ring_fallback_scrolled_and_deselected},
    {"ui.pro.prE_text_area_max_lines_and_wrap_select_all", test_pro_prE_text_area_max_lines_and_wrap_select_all},
    {"ui.pro.prE_toast_close_reentrancy_and_eviction", test_pro_prE_toast_close_reentrancy_and_eviction},
    {"ui.pro.prE_property_grid_reentrancy_and_no_shrink", test_pro_prE_property_grid_reentrancy_and_no_shrink},
    {"ui.pro.dock_space_prC_restored_float_window_focused", test_pro_dock_space_prC_restored_float_window_focused},
    {"ui.pro.dock_space_prC_detach_viewport_root_rejected", test_pro_dock_space_prC_detach_viewport_root_rejected},
    {"ui.pro.text_area_e2e_keyboard", test_pro_text_area_e2e_keyboard},
    {"ui.pro.paste_what_is_made_now", test_pro_paste_what_is_made_now},
    {"ui.pro.text_area_e2e_mouse", test_pro_text_area_e2e_mouse},
    {"ui.pro.pr335_review_fixes", test_pro_pr335_review_fixes},
    {"ui.pro.pr335_followups", test_pro_pr335_followups},
    {"ui.pro.ki286_stale_drag_base_oob", test_pro_ki286_stale_drag_base_oob},
    {"ui.pro.prI_combo_and_dockspace_fixes", test_pro_prI_combo_and_dockspace_fixes},
    {"ui.pro.combo_box_e2e_keyboard", test_pro_combo_box_e2e_keyboard},
    {"ui.pro.combo_box_e2e_mouse", test_pro_combo_box_e2e_mouse},
    {"ui.pro.toast_e2e_keyboard", test_pro_toast_e2e_keyboard},
    {"ui.pro.toast_e2e_mouse", test_pro_toast_e2e_mouse},
    {"ui.pro.pr3_table_view_prH_and_focus", test_pro_pr3_table_view_prH_and_focus},
    {"ui.pro.pr3_tree_view_prH_and_semantics", test_pro_pr3_tree_view_prH_and_semantics},
    {"ui.pro.pr3_property_grid_prH_and_nav", test_pro_pr3_property_grid_prH_and_nav},
    {"ui.pro.pr3_rich_text_prH_and_nolink_copy", test_pro_pr3_rich_text_prH_and_nolink_copy},
    {"ui.pro.pr3_spin_box_prH", test_pro_pr3_spin_box_prH},
    {"ui.pro.pr3_table_view_e2e_columns_and_multiselect", test_pro_pr3_table_view_e2e_columns_and_multiselect},
    {"ui.pro.pr3_property_grid_e2e_inline_editors", test_pro_pr3_property_grid_e2e_inline_editors},
    {"ui.pro.pr341_review_fixes", test_pro_pr341_review_fixes},
    {"ui.pro.pr338_review_fixes", test_pro_pr338_review_fixes},
    {"ui.pro.combo_box_editable_filterable_and_ro_prefix", test_pro_combo_box_editable_filterable_and_ro_prefix},
    {"ui.pro.divider_pixel_snap_fractional_dpi", test_pro_divider_pixel_snap_fractional_dpi},
    {"ui.pro.text_area_get_text_buf_cap_zero", test_pro_text_area_get_text_buf_cap_zero},
    {"ui.pro.table_and_tree_event_args", test_pro_table_and_tree_event_args},
    {"ui.pro.b4_w1_text_field_undo_reentry_and_maxlen", test_b4_w1_text_field_undo_reentry_and_maxlen},
    {"ui.pro.ki1102_text_field_undo_pure_delete_at_max_length", test_ki1102_text_field_undo_pure_delete_at_max_length},
    {"ui.pro.b4_w2_property_grid_reflection_and_get_value_refresh", test_b4_w2_property_grid_reflection_and_get_value_refresh},
    {"ui.pro.b4_w4_text_area_preedit_home_end_and_sem", test_b4_w4_text_area_preedit_home_end_and_sem},
    {"ui.pro.b4_w5_spin_box_binding_destroy_and_props_wheel", test_b4_w5_spin_box_binding_destroy_and_props_wheel},
    {"ui.pro.b4_w10_toast_virtual_clock_timeout", test_b4_w10_toast_virtual_clock_timeout},
    {"ui.pro.b4_w13_combo_box_escape_clamps_pre_open", test_b4_w13_combo_box_escape_clamps_pre_open},
    {"ui.pro.b4_p2_rich_text_oom", test_b4_p2_rich_text_oom},
    {"ui.pro.b4_p2_rich_text_grapheme_select", test_b4_p2_rich_text_grapheme_select},
    {"ui.pro.b4_p2_set_model_vtbl_size", test_b4_p2_set_model_vtbl_size},
    {"ui.pro.b4_p2_table_shift_columns_and_semantics", test_b4_p2_table_shift_columns_and_semantics},
    {"ui.pro.b4_p2_tree_dirty_semantics", test_b4_p2_tree_dirty_semantics},
    {"ui.pro.b4_p2_text_preedit_cap_and_noop", test_b4_p2_text_preedit_cap_and_noop},
    {"ui.pro.b4_p2_property_grid_and_toast_and_combo", test_b4_p2_property_grid_and_toast_and_combo},
    {"ui.pro.scan_n1_tree_table_clip_and_header_hit", test_scan_n1_tree_table_clip_and_header_hit},
    {"ui.pro.tree_rtl_opens_beside_the_bar", test_tree_rtl_opens_beside_the_bar},
    {"ui.pro.scan_wheel_dir_and_passthrough", test_scan_wheel_dir_and_passthrough},
    {"ui.pro.scan_n4_tree_table_scrollbars", test_scan_n4_tree_table_scrollbars},
    {"ui.pro.scan_table_scrollbars_and_columns", test_scan_table_scrollbars_and_columns},
    {"ui.pro.sr_scroll_view_destroyed_by_its_handler", test_sr_scroll_view_destroyed_by_its_handler},
    {"ui.pro.sr_wrapped_text_stays", test_sr_wrapped_text_stays},
    {"ui.pro.sr_text_ends", test_sr_text_ends},
    {"ui.pro.sr_text_page_per_notch", test_sr_text_page_per_notch},
    {"ui.pro.sr_table_bars_are_not_cells", test_sr_table_bars_are_not_cells},
    {"ui.pro.sr_spin_box_counts_every_notch", test_sr_spin_box_counts_every_notch},
    {"ui.pro.sr_fewer_rows_than_before", test_sr_fewer_rows_than_before},
    {"ui.pro.sr_no_memory_no_event", test_sr_no_memory_no_event},
    {"ui.pro.sr_ends_pass_the_wheel_on", test_sr_ends_pass_the_wheel_on},
    {"ui.pro.sr_tab_bar_wheel", test_sr_tab_bar_wheel},
    {"ui.pro.sr_rows_beside_the_bar", test_sr_rows_beside_the_bar},
    {"ui.pro.sr_every_widget_glides", test_sr_every_widget_glides},
    {"ui.pro.sr_split_double_click_handler", test_sr_split_double_click_handler},
    {"ui.pro.sr_editor_stays_in_the_grid", test_sr_editor_stays_in_the_grid},
    {"ui.pro.scan_property_grid_reload_in_semantics", test_scan_property_grid_reload_in_semantics},
    {"ui.pro.scan_tree_table_scroll_events_and_semantics", test_scan_tree_table_scroll_events_and_semantics},
    {"ui.pro.scan_property_grid_semantics_and_desc_h", test_scan_property_grid_semantics_and_desc_h},
    {"ui.pro.scan_n1_n4_offscreen_pixels", test_scan_n1_n4_offscreen_pixels},
    {"ui.pro.scan_ts_text_area_scroll_and_semantics", test_scan_ts_text_area_scroll_and_semantics},
    {"ui.pro.scan_ts_split_view_collapse_and_dblclick", test_scan_ts_split_view_collapse_and_dblclick},
    {"ui.pro.scan_ts_actions_scrollto_and_toast", test_scan_ts_actions_scrollto_and_toast},
    {"ui.pro.every_scrollbar_drags", test_every_scrollbar_drags},
    {"ui.pro.table_track_right_to_left", test_table_track_right_to_left},
    {"ui.pro.property_grid_beside_its_bar", test_property_grid_beside_its_bar},
    {"ui.pro.text_area_and_its_bars", test_text_area_and_its_bars},
    {"ui.pro.scrollbar_room", test_scrollbar_room},
    {"ui.pro.table_scrollbar_at_the_bottom", test_table_scrollbar_at_the_bottom},
    {"ui.pro.overlay_bar_always", test_overlay_bar_always},
    {"ui.pro.text_area_bar_corner", test_text_area_bar_corner},
    {"ui.pro.insets_ends", test_insets_ends},
    {"ui.pro.insets_keyboard", test_insets_keyboard},
    {"ui.pro.insets_rows_behind", test_insets_rows_behind},
    {"ui.pro.insets_and_classic_bars", test_insets_and_classic_bars},
    {"ui.pro.insets_size_of_the_view", test_insets_size_of_the_view},
    {"ui.pro.insets_out_of_range", test_insets_out_of_range},
    {"ui.pro.insets_list_scroll_to", test_insets_list_scroll_to},
    {"ui.pro.insets_scroll_into_view", test_insets_scroll_into_view},
    {"ui.pro.insets_sideways", test_insets_sideways},
    {"ui.pro.insets_drawn", test_insets_drawn},
    {"ui.pro.insets_like_a_smaller_one", test_insets_like_a_smaller_one},
    {"ui.pro.insets_details", test_insets_details},
    {"ui.pro.insets_row_higher_than_the_view", test_insets_row_higher_than_the_view},
    {"ui.pro.insets_wrapped_text", test_insets_wrapped_text},
    {"ui.pro.ki319_tree_bind_cache", test_pro_ki319_tree_bind_cache},
    {"ui.pro.ki319_table_bind_cache", test_pro_ki319_table_bind_cache},
    {"ui.pro.table_same_keys_other_contents", test_pro_table_same_keys_other_contents},
    {"ui.pro.table_rebinds_what_changed", test_pro_table_rebinds_what_changed},
    {"ui.pro.tree_rebinds_what_changed", test_pro_tree_rebinds_what_changed},
    {"ui.pro.drag_ends_when_disabled_or_hidden", test_pro_drag_ends_when_disabled_or_hidden},
    {"ui.pro.spin_box_text_input", test_pro_spin_box_text_input},
    {"ui.pro.destroy_while_typing_no_events", test_pro_destroy_while_typing_no_events},
    {"ui.pro.combo_box_tab_index", test_pro_combo_box_tab_index},
    {"ui.pro.combo_box_popup_width_follows", test_pro_combo_box_popup_width_follows},
    {"ui.pro.combo_box_selected_index_cb_mutates", test_pro_combo_box_selected_index_cb_mutates},
    {"ui.pro.combo_box_readonly_to_editable_text", test_pro_combo_box_readonly_to_editable_text},
    {"ui.pro.combo_box_unsubscribe_reentry_source_swap", test_pro_combo_box_unsubscribe_reentry_source_swap},
    {"ui.pro.combo_box_open_denied_by_model", test_pro_combo_box_open_denied_by_model},
    {"ui.pro.combo_box_open_prop_refused_on_failure", test_pro_combo_box_open_prop_refused_on_failure},
    {"ui.pro.combo_box_row_ctxs_reuse_dead_slots", test_pro_combo_box_row_ctxs_reuse_dead_slots},
    {"ui.pro.combo_box_editable_select_oom_atomic", test_pro_combo_box_editable_select_oom_atomic},
    {"ui.pro.tree_view_selection_mode_none", test_pro_tree_view_selection_mode_none},
    {"ui.pro.tree_view_rtl_keys", test_pro_tree_view_rtl_keys},
    {"ui.pro.ime_caret_updates_after_edits", test_pro_ime_caret_updates_after_edits},
    {"ui.pro.model_answers_at_once_widgets", test_pro_model_answers_at_once_widgets},
    {"ui.pro.table_tree_first_key_from_unselected", test_pro_table_tree_first_key_from_unselected},
    {"ui.pro.list_view_padding_visible_with_small_overscan", test_pro_list_view_padding_visible_with_small_overscan},
    {"ui.pro.list_view_set_selection_many_disjoint", test_pro_list_view_set_selection_many_disjoint},
};
LNV_TEST_SUITE_COUNT(ui_widgets_pro);
