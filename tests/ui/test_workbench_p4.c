/*
 * Lunivect UI Workbench PR 4 unit tests: CommandPalette (RFC-0028 §5, §11; T5-WB-04).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "../unit/test_synth_font.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"
#include "lunivect/ui_workbench.h"
#include "ui_gpu.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Wb4Env_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvUi *ui;
} Wb4Env_;

static bool wb4_env_init_(Wb4Env_ *e)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    memset(e, 0, sizeof(*e));
    if (lnv_tracking_allocator_init(&e->tr, NULL) != LNV_OK) return false;
    cd = lnv_context_desc_default();
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    ud = lnv_ui_desc_default();
    if (lnv_ui_create(e->ctx, &ud, &e->ui) != LNV_OK) {
        lnv_context_destroy(e->ctx);
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    return true;
}

static void wb4_env_destroy_(Wb4Env_ *e)
{
    LnvAllocStats st;
    if (e->ui != NULL) lnv_ui_destroy(e->ui);
    if (e->ctx != NULL) lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void wb4_pump_(LnvUi *ui, int64_t ts_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.time_ns = ts_ns;
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wb4_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* ==== 1. Deterministic multi-field fuzzy matching & ranking (CP-05, CP-06, CP-07) ============ */

static void test_cp_fuzzy_ranking(void)
{
    LnvWcpMatchResult_ m_label, m_name, m_contig, m_scatter, m_boundary, m_mid, m_short, m_long, m_miss;

    /* Label match strictly outranks name/category-only match (even Chinese label + English name). */
    lnv_wcp_fuzzy_match_cmd_("save", 4u, "Save File", "file.save", "File", &m_label);
    lnv_wcp_fuzzy_match_cmd_("save", 4u, "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x96\x87\xE4\xBB\xB6", "file.save", "File", &m_name);
    LNV_CHECK(m_label.matched && m_label.label_tier);
    LNV_CHECK(m_name.matched && !m_name.label_tier);
    LNV_CHECK(m_label.score > m_name.score);

    /* Multi-token query matching English command name on Chinese label works. */
    lnv_wcp_fuzzy_match_cmd_("file save", 9u, "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x96\x87\xE4\xBB\xB6", "file.save", "File", &m_name);
    LNV_CHECK(m_name.matched && !m_name.label_tier);

    /* UTF-8 Chinese label match hits label tier with exact byte spans. */
    lnv_wcp_fuzzy_match_cmd_("\xE4\xBF\x9D\xE5\xAD\x98", 6u,
                             "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x96\x87\xE4\xBB\xB6", "file.save", "File", &m_label);
    LNV_CHECK(m_label.matched && m_label.label_tier);
    LNV_CHECK_EQ_U64(m_label.span_count, 1u);
    LNV_CHECK_EQ_U64(m_label.spans[0].start, 0u);
    LNV_CHECK_EQ_U64(m_label.spans[0].len, 6u);

    /* Contiguous > scattered. */
    lnv_wcp_fuzzy_match_cmd_("open", 4u, "Open File", "file.open", NULL, &m_contig);
    lnv_wcp_fuzzy_match_cmd_("open", 4u, "Opt PEn", "view.opt", NULL, &m_scatter);
    LNV_CHECK(m_contig.matched && m_scatter.matched);
    LNV_CHECK(m_contig.contig_hits > m_scatter.contig_hits);
    LNV_CHECK(m_contig.score > m_scatter.score);

    /* Word boundary (camelCase / separator) > mid-word. */
    lnv_wcp_fuzzy_match_cmd_("sf", 2u, "SaveFile", "a", NULL, &m_boundary);
    lnv_wcp_fuzzy_match_cmd_("sf", 2u, "Asdfghjk", "b", NULL, &m_mid);
    LNV_CHECK(m_boundary.matched && m_mid.matched);
    LNV_CHECK(m_boundary.boundary_hits > m_mid.boundary_hits);
    LNV_CHECK(m_boundary.score > m_mid.score);

    /* Shorter candidate beats longer candidate on equal match quality. */
    lnv_wcp_fuzzy_match_cmd_("run", 3u, "Run", "c1", NULL, &m_short);
    lnv_wcp_fuzzy_match_cmd_("run", 3u, "Run All Project Tests", "c2", NULL, &m_long);
    LNV_CHECK(m_short.matched && m_long.matched);
    LNV_CHECK(m_short.score > m_long.score);

    /* Non-matching query fails cleanly. */
    lnv_wcp_fuzzy_match_cmd_("zzz", 3u, "Save File", "file.save", "File", &m_miss);
    LNV_CHECK(!m_miss.matched);
}

/* ==== 2. Focus resolution, scope shadowing, keyboard nav, exec order, a11y (CP-01..04, 12, 13) ==== */

typedef struct Wb4ExecCtx_ {
    LnvUi *ui;
    LnvNode expected_focus;
    uint32_t exec_count;
    LnvNode last_cmd_focus;
    uint32_t last_tag;
} Wb4ExecCtx_;

static void wb4_exec_global_(LnvUi *ui, LnvCommand cmd, void *user)
{
    Wb4ExecCtx_ *c = (Wb4ExecCtx_ *)user;
    LNV_UNUSED(cmd);
    c->exec_count++;
    c->last_tag = 1u;
    c->last_cmd_focus = lnv_ui_focused(ui);
}

static void wb4_exec_scoped_(LnvUi *ui, LnvCommand cmd, void *user)
{
    Wb4ExecCtx_ *c = (Wb4ExecCtx_ *)user;
    LNV_UNUSED(cmd);
    c->exec_count++;
    c->last_tag = 2u;
    c->last_cmd_focus = lnv_ui_focused(ui);
}

typedef struct Wb4SemRec_ {
    uint32_t live_count;
    char last_live[128];
} Wb4SemRec_;

static void wb4_sem_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    Wb4SemRec_ *r = (Wb4SemRec_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION && events[i].announcement != NULL) {
            r->live_count++;
            (void)snprintf(r->last_live, sizeof(r->last_live), "%s", events[i].announcement);
        }
    }
}

static void test_cp_focus_scope_keyboard_and_a11y(void)
{
    Wb4Env_ e;
    LnvNode scope = {0u}, tf = {0u}, pal = {0u};
    LnvCommand c_glob = {0u}, c_loc = {0u}, c_dis = {0u};
    LnvCommandDesc cd;
    Wb4ExecCtx_ ec;
    Wb4SemRec_ srec;
    LnvSemanticInfo sinfo;
    int64_t ts = 1000 * LNV_NS_PER_MS;

    LNV_CHECK(wb4_env_init_(&e));
    memset(&ec, 0, sizeof(ec));
    memset(&srec, 0, sizeof(srec));
    lnv_ui_set_semantic_observer(e.ui, wb4_sem_obs_, &srec);

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &scope));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal));
    LNV_CHECK_OK(lnv_node_append(e.ui, scope, tf));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), scope));

    ec.ui = e.ui;
    ec.expected_focus = tf;
    cd = lnv_command_desc_default();
    cd.name = "edit.run"; cd.label = "Alpha Run"; cd.category = "Edit"; cd.execute = wb4_exec_global_; cd.user = &ec;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_glob));
    cd.name = "edit.run"; cd.label = "Beta Scoped"; cd.category = "Edit"; cd.scope = scope;
    cd.execute = wb4_exec_scoped_; cd.user = &ec;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_loc));
    cd.name = "edit.off"; cd.label = "Disabled Cmd"; cd.scope = scope;
    cd.execute = wb4_exec_scoped_; cd.user = &ec;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_dis));
    lnv_ui_command_set_enabled(e.ui, c_dis, false);

    /* Focus tf before opening palette. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, tf, LNV_FOCUS_PROGRAM));
    wb4_pump_(e.ui, ts);

    /* Open palette -> captures previous_focus=tf, emits polite live announcement, role=DIALOG. */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, ts + 10 * LNV_NS_PER_MS);
    LNV_CHECK(srec.live_count >= 1u);
    memset(&sinfo, 0, sizeof(sinfo));
    sinfo.size = (uint32_t)sizeof(sinfo);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(pal), &sinfo));
    LNV_CHECK_EQ_U64(sinfo.base.role, LNV_ROLE_DIALOG);

    /* Double open rejected. */
    LNV_CHECK_EQ_INT(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""), LNV_ERR_PRECONDITION);

    /* Execute first item (Beta Scoped, since edit.run is shadowed by scope!). */
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, ts + 20 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, ts + 25 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(ec.exec_count, 1u);
    LNV_CHECK_EQ_U64(ec.last_tag, 2u);
    /* Focus MUST already be restored to tf BEFORE execute callback ran! */
    LNV_CHECK_EQ_U64(ec.last_cmd_focus.id, tf.id);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, tf.id);

    /* Disabled item: open with "Disabled Cmd", Return must NOT execute or close. */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "Disabled Cmd"));
    wb4_pump_(e.ui, ts + 40 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, ts + 50 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, ts + 55 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(ec.exec_count, 1u);

    /* Escape closes and restores focus to tf. */
    wb4_key_(e.ui, LNV_KEY_ESCAPE, 0u, ts + 60 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, ts + 65 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, tf.id);

    /* Keyboard Down wraps and selects second item cleanly (empty query has 2 items: Beta Scoped, Disabled Cmd). */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, ts + 80 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_DOWN, 0u, ts + 85 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_UP, 0u, ts + 90 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, ts + 95 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, ts + 100 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(ec.exec_count, 2u);
    LNV_CHECK_EQ_U64(ec.last_tag, 2u);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

/* ==== 3. Custom providers, prefix stripping, async ref-counted token safety (CP-08..11) ====== */

typedef struct Wb4ProvCtx_ {
    LnvPaletteQuery *held;
    char last_text[128];
    uint32_t query_calls;
    uint32_t exec_calls;
    uint64_t last_item_id;
} Wb4ProvCtx_;

static void wb4_prov_query_(void *user, LnvPaletteQuery *q)
{
    Wb4ProvCtx_ *pc = (Wb4ProvCtx_ *)user;
    size_t len = 0u;
    const char *t = lnv_palette_query_text(q, &len);
    pc->query_calls++;
    (void)snprintf(pc->last_text, sizeof(pc->last_text), "%s", t);
    if (pc->held != NULL) lnv_palette_query_release(pc->held);
    lnv_palette_query_retain(q);
    pc->held = q;
}

static void wb4_prov_exec_(void *user, uint64_t item_id)
{
    Wb4ProvCtx_ *pc = (Wb4ProvCtx_ *)user;
    pc->exec_calls++;
    pc->last_item_id = item_id;
}

typedef struct Wb4WorkerArgs_ {
    LnvPaletteQuery *q;
    LnvAtomicU32 started;
    uint32_t polls;
    bool saw_cancelled;
} Wb4WorkerArgs_;

static void wb4_worker_fn_(void *user)
{
    Wb4WorkerArgs_ *wa = (Wb4WorkerArgs_ *)user;
    size_t len = 0u;
    lnv_atomic_store_u32(&wa->started, 1u, LNV_ORDER_RELEASE);
    while (!lnv_palette_query_is_cancelled(wa->q) && wa->polls < 10000000u) {
        (void)lnv_palette_query_text(wa->q, &len);
        (void)lnv_palette_query_max_results(wa->q);
        wa->polls++;
    }
    wa->saw_cancelled = lnv_palette_query_is_cancelled(wa->q);
    lnv_palette_query_release(wa->q);
}

static void test_cp_providers_and_async_tokens(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u}, pal2 = {0u};
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u, extra_id = 0u;
    Wb4ProvCtx_ pc;
    LnvPaletteItem item;
    bool accepted = true;
    uint32_t i;

    LNV_CHECK(wb4_env_init_(&e));
    memset(&pc, 0, sizeof(pc));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal2));

    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = "@";
    pd.placeholder_utf8 = "Go to symbol...";
    pd.query = wb4_prov_query_;
    pd.execute = wb4_prov_exec_;
    pd.user = &pc;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    LNV_CHECK(pid != 0u);
    /* Duplicate prefix rejected. */
    LNV_CHECK_EQ_INT(lnv_command_palette_add_provider(e.ui, pal, &pd, &extra_id), LNV_ERR_ALREADY_EXISTS);

    /* Limit of 16 providers enforced. */
    for (i = 1u; i < LNV_PALETTE_MAX_PROVIDERS; ++i) {
        char pfx[16];
        (void)snprintf(pfx, sizeof(pfx), "#%u", (unsigned)i);
        pd.prefix_utf8 = pfx;
        LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &extra_id));
    }
    pd.prefix_utf8 = ":over";
    LNV_CHECK_EQ_INT(lnv_command_palette_add_provider(e.ui, pal, &pd, &extra_id), LNV_ERR_LIMIT_EXCEEDED);

    /* Prefix stripped when passed to provider. */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@mySymbol"));
    LNV_CHECK_EQ_U64(pc.query_calls, 1u);
    LNV_CHECK(strcmp(pc.last_text, "mySymbol") == 0);
    LNV_CHECK(!lnv_palette_query_is_cancelled(pc.held));

    /* Foreign palette rejects submission cleanly (LNV_OK, accepted=false). */
    memset(&item, 0, sizeof(item));
    item.item_id = 42u;
    item.label_utf8 = "mySymbol()";
    item.enabled = true;
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal2, pc.held, &item, 1u, true, &accepted));
    LNV_CHECK(!accepted);

    /* Bad flags rejected. */
    item.flags = 1u;
    LNV_CHECK_EQ_INT(lnv_command_palette_submit_results(e.ui, pal, pc.held, &item, 1u, true, &accepted),
                     LNV_ERR_INVALID_ARGUMENT);
    item.flags = 0u;

    /* Valid submission accepted. */
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, pc.held, &item, 1u, true, &accepted));
    LNV_CHECK(accepted);

    /* Close cancels token; subsequent submit discarded. */
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    LNV_CHECK(lnv_palette_query_is_cancelled(pc.held));
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, pc.held, &item, 1u, true, &accepted));
    LNV_CHECK(!accepted);

    /* Worker thread outliving palette & LnvUi destruction MUST stay UAF-free! */
    {
        Wb4WorkerArgs_ wa;
        LnvThread *th = NULL;
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@async"));
        memset(&wa, 0, sizeof(wa));
        wa.q = pc.held;
        lnv_palette_query_retain(wa.q);
        lnv_atomic_store_u32(&wa.started, 0u, LNV_ORDER_RELAXED);
        LNV_CHECK_OK(lnv_thread_create(NULL, wb4_worker_fn_, &wa, "cp-test-worker", &th));
        while (lnv_atomic_load_u32(&wa.started, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_cpu_relax();
        }
        /* Destroy palette AND entire LnvUi while worker thread still holds & polls wa.q! */
        lnv_palette_query_release(pc.held);
        pc.held = NULL;
        lnv_node_destroy(e.ui, pal);
        lnv_node_destroy(e.ui, pal2);
        wb4_env_destroy_(&e);
        lnv_thread_join(th);
        LNV_CHECK(wa.saw_cancelled);
    }
}

/* ==== 4. 10,000-command fuzzy match timing (CP-15) =========================================== */

static void test_cp_scale_10k_perf(void)
{
    enum { N = 10000 };
    static char labels[N][48];
    static char names[N][48];
    static char cats[N][16];
    uint32_t i, iter;
    int64_t times[5];

    for (i = 0u; i < N; ++i) {
        (void)snprintf(labels[i], sizeof(labels[i]), "Action Item %u Save Document", (unsigned)i);
        (void)snprintf(names[i], sizeof(names[i]), "mod%u.action.save_%u", (unsigned)(i % 64u), (unsigned)i);
        (void)snprintf(cats[i], sizeof(cats[i]), "Cat%u", (unsigned)(i % 16u));
    }

    for (iter = 0u; iter < 5u; ++iter) {
        int64_t t0 = lnv_time_now_ns();
        uint32_t hits = 0u;
        for (i = 0u; i < N; ++i) {
            LnvWcpMatchResult_ mr;
            lnv_wcp_fuzzy_match_cmd_("save doc", 8u, labels[i], names[i], cats[i], &mr);
            if (mr.matched) hits++;
        }
        times[iter] = lnv_time_now_ns() - t0;
        LNV_CHECK_EQ_U64(hits, N);
    }
    /* Sort 5 timings and print median. */
    for (i = 1u; i < 5u; ++i) {
        int64_t k = times[i];
        uint32_t j = i;
        while (j > 0u && times[j - 1u] > k) { times[j] = times[j - 1u]; j--; }
        times[j] = k;
    }
    printf("[cp-bench] 10000 cmds fuzzy scan median: %.3f ms\n", (double)times[2] / 1e6);
    LNV_CHECK(times[2] < 50LL * LNV_NS_PER_MS);
}

/* ==== 5. Font-loaded offscreen rendering snapshots & pixel assertions (CP-14, CP-16) ========= */

static uint32_t wb4_count_diff_px_(const uint8_t *px, uint32_t w, uint32_t h, LnvColor8 bg)
{
    uint32_t i, diff = 0u;
    for (i = 0u; i < w * h; ++i) {
        int dr = (int)px[i * 4u + 0u] - (int)bg.r;
        int dg = (int)px[i * 4u + 1u] - (int)bg.g;
        int db = (int)px[i * 4u + 2u] - (int)bg.b;
        if (dr < 0) dr = -dr;
        if (dg < 0) dg = -dg;
        if (db < 0) db = -db;
        if (dr + dg + db > 18) diff++;
    }
    return diff;
}

static void wb4_save_ppm_(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    const size_t n = (size_t)w * h;
    LnvStrBuf file;
    size_t i;
    LnvResult r;
    lnv_strbuf_init(&file, NULL);
    r = lnv_strbuf_appendf(&file, "P6\n%u %u\n255\n", (unsigned)w, (unsigned)h);
    for (i = 0u; r == LNV_OK && i < n; ++i) r = lnv_strbuf_append(&file, lnv_str_make((const char *)&rgba[i * 4u], 3u));
    if (r == LNV_OK) r = lnv_fs_write_all(path, lnv_strbuf_cstr(&file), file.len, LNV_FS_REPLACE);
    if (r != LNV_OK) printf("  %s was not written (%d)\n", path, (int)r);
    lnv_strbuf_destroy(&file);
}

static void test_cp_snapshots_and_pixels(void)
{
    Wb4Env_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2DDesc rdesc = lnv_render2d_desc_default();
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUiDesc ud;
    LnvUi *ui = NULL;
    LnvNode pal = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    static const struct {
        const char *tag;
        LnvBuiltinTheme theme;
        const char *query;
        float scale;
    } k_cases[] = {
        {"dark_100", LNV_BUILTIN_THEME_DARK, "save", 1.0f},
        {"light_200", LNV_BUILTIN_THEME_LIGHT, "save", 2.0f},
        {"empty_100", LNV_BUILTIN_THEME_DARK, "zzzz_nomatch", 1.0f},
    };
    size_t ci;

    LNV_CHECK(wb4_env_init_(&e));
#if defined(__APPLE__)
    gdd.flags = 0u;
#else
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK || dev == NULL) {
        wb4_env_destroy_(&e);
        return;
    }
    LNV_CHECK_OK(lnv_render2d_create(dev, &rdesc, &r2d));
    LNV_CHECK_OK(lnv_text_engine_create(e.ctx, NULL, &te));
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    LNV_CHECK(ttf != NULL && ttf_size > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf; src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd); fcd.sources = &src; fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_font_collection_create(te, &fcd, &fc));
    }

    ud = lnv_ui_desc_default();
    ud.render2d = r2d; ud.text = te; ud.fonts = fc;
    LNV_CHECK_OK(lnv_ui_create(e.ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));

    cd = lnv_command_desc_default();
    cd.execute = wb4_exec_global_;
    cd.name = "file.save"; cd.label = "Save File"; cd.category = "File"; cd.icon_name = "search";
    cd.shortcut.key = (LnvKey)'s'; cd.shortcut.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
    cd.name = "file.saveAll"; cd.label = "Save All Files"; cd.category = "File"; cd.shortcut.mods = LNV_MOD_CTRL | LNV_MOD_SHIFT;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal));

    for (ci = 0u; ci < sizeof(k_cases) / sizeof(k_cases[0]); ++ci) {
        uint32_t pw = (uint32_t)(640.0f * k_cases[ci].scale);
        uint32_t ph = (uint32_t)(300.0f * k_cases[ci].scale);
        uint32_t pitch = ((pw * 4u + 255u) / 256u) * 256u;
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
        LnvGpuBuffer rb = {0u};
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvRender2DTarget tgt;
        LnvCanvas *canvas = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LnvTheme *th = NULL;
        LnvColor8 clear_c = lnv_color8(20u, 22u, 28u, 255u);
        uint8_t *raw_buf;
        uint8_t *rgba;
        uint32_t y;
        char path[128];

        LNV_CHECK_OK(lnv_theme_create_builtin(e.ctx, k_cases[ci].theme, NULL, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
        lnv_theme_release(th);
        LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, k_cases[ci].query));

        td.width = pw; td.height = ph; td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
        bd.byte_size = (uint64_t)pitch * (uint64_t)ph;
        bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));

        fi.width = 640.0f; fi.height = 300.0f; fi.content_scale = k_cases[ci].scale;
        fi.time_ns = (int64_t)(ci + 1u) * 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        memset(&tgt, 0, sizeof(tgt));
        tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.content_scale = k_cases[ci].scale;
        tgt.load = LNV_GPU_LOAD_CLEAR; tgt.clear_color = clear_c;
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));

        memset(&reg, 0, sizeof(reg));
        reg.width = pw; reg.height = ph;
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));

        raw_buf = (uint8_t *)malloc((size_t)pitch * (size_t)ph);
        rgba = (uint8_t *)malloc((size_t)pw * (size_t)ph * 4u);
        LNV_CHECK(raw_buf != NULL && rgba != NULL);
        LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, raw_buf, (size_t)pitch * (size_t)ph));
        for (y = 0u; y < ph; ++y) {
            memcpy(rgba + (size_t)y * pw * 4u, raw_buf + (size_t)y * pitch, (size_t)pw * 4u);
        }
        free(raw_buf);

        /* Must draw substantial non-background pixels (palette card, rows, highlights, or empty state). */
        LNV_CHECK(wb4_count_diff_px_(rgba, pw, ph, clear_c) > (pw * ph) / 6u);
        {
            const char *shot_dir = NULL;
#if defined(_MSC_VER)
            char *shot_owned = NULL;
            size_t shot_len = 0u;
            if (_dupenv_s(&shot_owned, &shot_len, "LNV_WB04_SHOT_DIR") == 0) shot_dir = shot_owned;
#else
            shot_dir = getenv("LNV_WB04_SHOT_DIR");
#endif
            if (shot_dir != NULL && shot_dir[0] != '\0') {
                (void)snprintf(path, sizeof(path), "%s/wb04_%s.ppm", shot_dir, k_cases[ci].tag);
                wb4_save_ppm_(path, rgba, pw, ph);
            }
#if defined(_MSC_VER)
            free(shot_owned);
#endif
        }
        free(rgba);

        LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, rt);
    }

    lnv_node_destroy(ui, pal);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb4_env_destroy_(&e);
}

static void wb4_text_(LnvUi *ui, const char *utf8, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = ts_ns;
    ev.u.text.text = utf8;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb4_noop_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static void test_rv430_b1_4000_cmds_open_type_perf(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c;
    LnvCommandDesc cd;
    char names[64][32];
    char lbls[64][32];
    uint32_t i;
    int64_t t0, t1;
    double elapsed_ms;

    LNV_REQUIRE(wb4_env_init_(&e));
    for (i = 0u; i < 4000u; ++i) {
        char nm[40], lb[48];
        (void)snprintf(nm, sizeof(nm), "perf.cmd.%u", (unsigned)i);
        (void)snprintf(lb, sizeof(lb), "Command %u Save", (unsigned)i);
        cd = lnv_command_desc_default();
        cd.name = nm;
        cd.label = lb;
        cd.execute = wb4_noop_exec_;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c) == LNV_OK);
    }
    (void)names;
    (void)lbls;
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    t1 = lnv_time_now_ns();
    elapsed_ms = (double)(t1 - t0) / 1.0e6;
    printf("    [rv430-b1] 4000 cmds open: %.2f ms\n", elapsed_ms);
    LNV_CHECK(elapsed_ms < 150.0);

    t0 = lnv_time_now_ns();
    wb4_text_(e.ui, "s", 40 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    t1 = lnv_time_now_ns();
    elapsed_ms = (double)(t1 - t0) / 1.0e6;
    printf("    [rv430-b1] 4000 cmds type 's': %.2f ms\n", elapsed_ms);
    LNV_CHECK(elapsed_ms < 150.0);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_nb9_builtin_query_oom(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c;
    LnvCommandDesc cd;
    uint32_t i, step;
    bool saw_oom = false;

    LNV_REQUIRE(wb4_env_init_(&e));
    for (i = 0u; i < 8u; ++i) {
        char nm[32], lb[32];
        (void)snprintf(nm, sizeof(nm), "oom.cmd.%u", (unsigned)i);
        (void)snprintf(lb, sizeof(lb), "Oom Item %u", (unsigned)i);
        cd = lnv_command_desc_default();
        cd.name = nm;
        cd.label = lb;
        cd.execute = wb4_noop_exec_;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);

    for (step = 0u; step < 30u; ++step) {
        LnvResult r;
        lnv_tracking_allocator_fail_after(&e.tr, (int64_t)step);
        r = lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "");
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        if (r == LNV_ERR_OUT_OF_MEMORY) {
            saw_oom = true;
            /* Ensure palette stays closed / consistent on OOM. */
            LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
        } else {
            LNV_CHECK_OK(r);
            LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
        }
    }
    LNV_CHECK(saw_oom);
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void wb4_ptr_(LnvUi *ui, LnvEventType type, float x, float y, LnvPointerButton btn,
                     LnvPointerType pt, uint32_t pid, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts_ns;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = btn;
    ev.u.pointer.pointer_type = pt;
    ev.u.pointer.pointer_id = pid;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void test_rv430_b2_rtl_labels_visible(void)
{
    Wb4Env_ e;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_sz = 0u;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode pal = {0u};
    LnvCommand c;
    LnvCommandDesc cd;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    const uint32_t W = 640u, H = 260u;
    const uint32_t PITCH = (W * 4u + 255u) & ~255u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvRender2DTarget tgt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t *raw = NULL;
    LnvRect pb;
    uint8_t bg[3];
    uint32_t x, y, diff_px = 0u;

    LNV_REQUIRE(wb4_env_init_(&e));
    gd.backend = LNV_GPU_BACKEND_D3D11;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(e.ctx, &gd, &dev) != LNV_OK) {
        wb4_env_destroy_(&e);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(e.ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = (const uint8_t *)ttf;
        src.data_size = ttf_sz;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u)); /* RTL */
    cd = lnv_command_desc_default();
    cd.name = "rtl.save";
    cd.label = "Save";
    cd.execute = wb4_noop_exec_;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);

    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, ""));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.clear_color = lnv_color8(24u, 26u, 32u, 255u); tgt.content_scale = 1.0f; tgt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    raw = (uint8_t *)malloc((size_t)PITCH * H);
    LNV_REQUIRE(raw != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)PITCH * H) == LNV_OK);

    pb = lnv_node_window_bounds(ui, pal);
    /* Sample row 0 right side where "Save" label MUST appear in RTL (no icon, no shortcut). */
    bg[0] = raw[(size_t)((uint32_t)pb.y + 48u) * PITCH + (size_t)((uint32_t)(pb.x + pb.w * 0.5f)) * 4u + 0u];
    bg[1] = raw[(size_t)((uint32_t)pb.y + 48u) * PITCH + (size_t)((uint32_t)(pb.x + pb.w * 0.5f)) * 4u + 1u];
    bg[2] = raw[(size_t)((uint32_t)pb.y + 48u) * PITCH + (size_t)((uint32_t)(pb.x + pb.w * 0.5f)) * 4u + 2u];
    for (y = (uint32_t)pb.y + 50u; y < (uint32_t)pb.y + 76u && y < H; ++y) {
        for (x = (uint32_t)(pb.x + pb.w) - 100u; x < (uint32_t)(pb.x + pb.w) - 10u && x < W; ++x) {
            const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) + abs((int)p[2] - (int)bg[2]) > 80) {
                diff_px++;
            }
        }
    }
    LNV_CHECK(diff_px > 20u);

    free(raw);
    LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
    lnv_node_destroy(ui, pal);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb4_env_destroy_(&e);
}

static void test_rv430_b3_initial_query_caret_at_end(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvValue v;
    const LnvUiNode_ *pn;

    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "fi"));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    wb4_text_(e.ui, "l", 40 * LNV_NS_PER_MS);
    wb4_text_(e.ui, "e", 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);

    pn = lnv_ui_get_node_(e.ui, pal);
    LNV_REQUIRE(pn != NULL && pn->first_child.id != 0u);
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(e.ui, pn->first_child, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && strcmp(v.u.str.ptr, "file") == 0);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_b4_fixed_top_edge(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c;
    LnvCommandDesc cd;
    uint32_t i;
    LnvRect b_many, b_one;

    LNV_REQUIRE(wb4_env_init_(&e));
    for (i = 0u; i < 30u; ++i) {
        char nm[32], lb[32];
        (void)snprintf(nm, sizeof(nm), "top.c.%u", (unsigned)i);
        (void)snprintf(lb, sizeof(lb), (i == 0u) ? "UniqueZebra" : "Common Item %u", (unsigned)i);
        cd = lnv_command_desc_default();
        cd.name = nm; cd.label = lb; cd.execute = wb4_noop_exec_;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    b_many = lnv_node_window_bounds(e.ui, pal);
    LNV_CHECK(fabsf(b_many.y - 72.0f) <= 1.0f); /* floor(600 * 0.12) = 72 */

    wb4_text_(e.ui, "UniqueZebra", 40 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    b_one = lnv_node_window_bounds(e.ui, pal);
    LNV_CHECK(b_one.h < b_many.h - 100.0f);
    LNV_CHECK(fabsf(b_one.y - b_many.y) <= 0.5f);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void wb4_count_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    (*cnt)++;
}

static void test_rv430_b5_pointer_left_release_and_touch_drag(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c[20];
    LnvCommandDesc cd;
    uint32_t exec_cnt = 0u, i;
    LnvRect pb;
    float rx, ry0, ry1;

    LNV_REQUIRE(wb4_env_init_(&e));
    for (i = 0u; i < 20u; ++i) {
        char nm[32], lb[32];
        (void)snprintf(nm, sizeof(nm), "ptr.c.%u", (unsigned)i);
        (void)snprintf(lb, sizeof(lb), "Pointer Row %02u", (unsigned)i);
        cd = lnv_command_desc_default();
        cd.name = nm; cd.label = lb; cd.execute = wb4_count_exec_; cd.user = &exec_cnt;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c[i]) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    pb = lnv_node_window_bounds(e.ui, pal);
    rx = pb.x + pb.w * 0.5f;
    ry0 = pb.y + 45.0f + 17.0f;
    ry1 = ry0 + 34.0f;

    /* 1. Right-click -> 0 executions. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, rx, ry0, LNV_BUTTON_RIGHT, LNV_POINTER_MOUSE, 0u, 40 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, rx, ry0, LNV_BUTTON_RIGHT, LNV_POINTER_MOUSE, 0u, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 0u);

    /* 2. Middle-click -> 0 executions. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, rx, ry0, LNV_BUTTON_MIDDLE, LNV_POINTER_MOUSE, 0u, 50 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, rx, ry0, LNV_BUTTON_MIDDLE, LNV_POINTER_MOUSE, 0u, 54 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 58 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 0u);

    /* 3. Left press only (without release) -> 0 executions. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, rx, ry0, LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 60 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 0u);

    /* 4. Release on a DIFFERENT row -> 0 executions. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, rx, ry1, LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 68 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 72 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 0u);

    /* 5. Touch press + drag > 8 DIP -> 0 executions (scroll instead). */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, rx, ry1, LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 1u, 80 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_MOVE, rx, ry1 - 40.0f, LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 1u, 84 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, rx, ry1 - 40.0f, LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 1u, 88 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 92 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 0u);

    /* 6. Left press + release on SAME row -> 1 execution. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, rx, ry0, LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 100 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, rx, ry0, LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 104 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 108 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 1u);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_b6_blank_click_and_tab_keep_input_focus(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    const LnvUiNode_ *pn;
    LnvRect pb;
    LnvValue v;

    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    pn = lnv_ui_get_node_(e.ui, pal);
    LNV_REQUIRE(pn != NULL && pn->first_child.id != 0u);
    pb = lnv_node_window_bounds(e.ui, pal);

    /* Click on "No matching commands" empty region inside palette. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, pb.x + pb.w * 0.5f, pb.y + pb.h - 20.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 40 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, pb.x + pb.w * 0.5f, pb.y + pb.h - 20.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 44 * LNV_NS_PER_MS);
    wb4_text_(e.ui, "a", 48 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 52 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(e.ui->focused_node.id, pn->first_child.id);

    /* Press Tab inside palette -> focus must stay on input_tf. */
    wb4_key_(e.ui, LNV_KEY_TAB, 0u, 60 * LNV_NS_PER_MS);
    wb4_text_(e.ui, "b", 64 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 68 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(e.ui->focused_node.id, pn->first_child.id);
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(e.ui, pn->first_child, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && strcmp(v.u.str.ptr, "ab") == 0);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

typedef struct Rv430B7Ctx_ {
    LnvNode pal;
    uint32_t fired;
} Rv430B7Ctx_;

static void rv430_b7_destroy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Rv430B7Ctx_ *c = (Rv430B7Ctx_ *)user;
    LNV_UNUSED(ev);
    if (c->fired++ > 0u) return;
    lnv_node_destroy(ui, c->pal);
}

static void test_rv430_b7_open_close_destroy_reentrancy(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        Wb4Env_ e;
        LnvNode ed = {0u}, pal = {0u};
        Rv430B7Ctx_ bc;
        LNV_REQUIRE(wb4_env_init_(&e));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), ed));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(e.ui, ed, LNV_FOCUS_PROGRAM));

        bc.pal = pal;
        bc.fired = 0u;
        if (mode == 0) {
            LNV_CHECK_OK(lnv_node_on(e.ui, ed, LNV_UI_EVENT_FOCUS_LOST, 0u, rv430_b7_destroy_cb_, &bc, NULL));
            (void)lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "x");
        } else if (mode == 1) {
            LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
            wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_on(e.ui, ed, LNV_UI_EVENT_FOCUS_GAINED, 0u, rv430_b7_destroy_cb_, &bc, NULL));
            (void)lnv_command_palette_close(e.ui, pal);
        } else {
            LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
            wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_on(e.ui, pal, LNV_UI_EVENT_POPUP_CLOSED, LNV_HANDLER_HANDLED_TOO,
                                     rv430_b7_destroy_cb_, &bc, NULL));
            (void)lnv_command_palette_close(e.ui, pal);
        }
        LNV_CHECK(bc.fired >= 1u);
        LNV_CHECK(lnv_ui_get_node_(e.ui, pal) == NULL);
        wb4_env_destroy_(&e);
    }
}

typedef struct Rv430B8Ctx_ {
    LnvUi *ui;
    LnvNode pal;
    LnvPaletteProviderId pid;
    int mode;
    bool ok;
} Rv430B8Ctx_;

static void rv430_b8_query_cb_(void *user, LnvPaletteQuery *q)
{
    Rv430B8Ctx_ *c = (Rv430B8Ctx_ *)user;
    size_t len = 0u;
    const char *txt;
    if (c->mode == 0) {
        (void)lnv_command_palette_close(c->ui, c->pal);
    } else if (c->mode == 1) {
        lnv_command_palette_remove_provider(c->ui, c->pal, c->pid);
    } else {
        lnv_node_destroy(c->ui, c->pal);
    }
    txt = lnv_palette_query_text(q, &len);
    c->ok = lnv_palette_query_is_cancelled(q) && len == 3u && strcmp(txt, "abc") == 0;
}

static void rv430_b8_exec_cb_(void *user, uint64_t item_id)
{
    LNV_UNUSED(user);
    LNV_UNUSED(item_id);
}

static void test_rv430_b8_query_callback_self_mutation(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvPaletteProviderDesc pd;
        Rv430B8Ctx_ bc;
        LNV_REQUIRE(wb4_env_init_(&e));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        memset(&bc, 0, sizeof(bc));
        bc.ui = e.ui; bc.pal = pal; bc.mode = mode;
        pd = lnv_palette_provider_desc_default();
        pd.prefix_utf8 = "@";
        pd.query = rv430_b8_query_cb_;
        pd.execute = rv430_b8_exec_cb_;
        pd.user = &bc;
        LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &bc.pid));
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        (void)lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@abc");
        LNV_CHECK(bc.ok);
        if (lnv_ui_get_node_(e.ui, pal) != NULL) {
            (void)lnv_command_palette_close(e.ui, pal);
            lnv_node_destroy(e.ui, pal);
        }
        wb4_env_destroy_(&e);
    }
}

static void rv430_nb7_closed_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*cnt)++;
}

static void test_rv430_nb7_popup_closed_visible(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    uint32_t closed_cnt = 0u;
    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    LNV_CHECK_OK(lnv_node_on(e.ui, pal, LNV_UI_EVENT_POPUP_CLOSED, 0u, rv430_nb7_closed_cb_, &closed_cnt, NULL));
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    LNV_CHECK_EQ_U64(closed_cnt, 1u);
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_nb8_repeat_return_ignored(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    uint32_t exec_cnt = 0u;
    LnvEvent ev;
    LNV_REQUIRE(wb4_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.name = "nb8.run"; cd.label = "Run"; cd.execute = wb4_count_exec_; cd.user = &exec_cnt;
    LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = 40 * LNV_NS_PER_MS;
    ev.u.key.key = LNV_KEY_RETURN;
    ev.u.key.repeat = true;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
    wb4_pump_(e.ui, 44 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 0u);

    /* Non-repeat Return executes normally. */
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, 50 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 54 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 1u);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

typedef struct Rv430Nb11Ctx_ {
    LnvUi *ui;
    LnvNode pal;
} Rv430Nb11Ctx_;

static void rv430_nb11_query_cb_(void *user, LnvPaletteQuery *q)
{
    Rv430Nb11Ctx_ *c = (Rv430Nb11Ctx_ *)user;
    LnvPaletteItem it;
    bool acc = false;
    memset(&it, 0, sizeof(it));
    it.item_id = 42u; it.label_utf8 = "Symbol Foo"; it.enabled = true;
    (void)lnv_command_palette_submit_results(c->ui, c->pal, q, &it, 1u, true, &acc);
}

static void test_rv430_nb11_remove_provider_marks_dirty(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u;
    Rv430Nb11Ctx_ ctx;
    int64_t dl = 0;

    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    ctx.ui = e.ui; ctx.pal = pal;
    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = "@"; pd.query = rv430_nb11_query_cb_; pd.execute = rv430_b8_exec_cb_; pd.user = &ctx;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@foo"));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(e.ui, &dl));

    lnv_command_palette_remove_provider(e.ui, pal, pid);
    LNV_CHECK(lnv_ui_needs_frame(e.ui, &dl));

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_b9_codepoint_and_contiguous_match(void)
{
    LnvWcpMatchResult_ m1, m2, m3;
    /* 1. Chinese single-char "件" in "保存文件" (UTF-8 bytes: 保=0..3, 存=3..6, 文=6..9, 件=9..12). */
    lnv_wcp_fuzzy_match_cmd_("\xE4\xBB\xB6", 3u,
                             "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x96\x87\xE4\xBB\xB6",
                             "file.save", "File", &m1);
    LNV_CHECK(m1.matched && m1.label_tier);
    LNV_CHECK_EQ_U64(m1.span_count, 1u);
    LNV_CHECK_EQ_U64(m1.spans[0].start, 9u);
    LNV_CHECK_EQ_U64(m1.spans[0].len, 3u);

    /* 2. "挺" MUST NOT match "打开最近使用的工作区" (byte-split false positive). */
    lnv_wcp_fuzzy_match_cmd_("\xE6\x8C\xBA", 3u,
                             "\xE6\x89\x93\xE5\xBC\x80\xE6\x9C\x80\xE8\xBF\x91\xE4\xBD\xBF\xE7\x94\xA8\xE7\x9A\x84\xE5\xB7\xA5\xE4\xBD\x9C\xE5\x8C\xBA",
                             "ws.open", "Workspace", &m2);
    LNV_CHECK(!m2.matched);

    /* 3. NB1: "run" prefers word-boundary "Reset Run Config" over mid-word "Truncate Log". */
    lnv_wcp_fuzzy_match_cmd_("run", 3u, "Reset Run Config", "cfg.reset", "Run", &m1);
    lnv_wcp_fuzzy_match_cmd_("run", 3u, "Truncate Log", "log.trunc", "Log", &m2);
    LNV_CHECK(m1.matched && m2.matched);
    LNV_CHECK(m1.score > m2.score);

    /* 4. NB1: "open" prefers contiguous "Copy Open File Path" over subsequence "Old Pending Tasks". */
    lnv_wcp_fuzzy_match_cmd_("open", 4u, "Copy Open File Path", "path.copy", "File", &m1);
    lnv_wcp_fuzzy_match_cmd_("open", 4u, "Old Pending Tasks", "tasks.old", "Tasks", &m2);
    LNV_CHECK(m1.matched && m2.matched);
    LNV_CHECK(m1.score > m2.score);

    /* 5. NB1: "save" in "Disable Save on Exit" highlights contiguous "Save" (1 span, offset 8, len 4). */
    lnv_wcp_fuzzy_match_cmd_("save", 4u, "Disable Save on Exit", "exit.save", "File", &m3);
    LNV_CHECK(m3.matched);
    LNV_CHECK_EQ_U64(m3.span_count, 1u);
    LNV_CHECK_EQ_U64(m3.spans[0].start, 8u);
    LNV_CHECK_EQ_U64(m3.spans[0].len, 4u);
}

static void test_rv430_nb2_mnemonic_stripped_and_nb12_span_boundary(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c1 = {0u}, c2 = {0u};
    LnvCommandDesc cd;
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u;
    Rv430Nb11Ctx_ ctx;
    const LnvUiNode_ *pn;

    LNV_REQUIRE(wb4_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.name = "nb2.save"; cd.label = "&Save"; cd.execute = wb4_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    cd.name = "nb2.find"; cd.label = "Find && Replace"; cd.execute = wb4_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);

    /* NB2: verify displayed/semantic label strips '&' -> "Save" and "Find & Replace". */
    {
        LnvSemanticId ids[8];
        uint32_t sc = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 8u);
        bool saw_save = false, saw_find = false;
        uint32_t i;
        for (i = 0u; i < sc; ++i) {
            LnvSemanticInfo si = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(e.ui, ids[i], &si) == LNV_OK && si.base.name != NULL) {
                if (strcmp(si.base.name, "Save") == 0) saw_save = true;
                if (strcmp(si.base.name, "Find & Replace") == 0) saw_find = true;
            }
        }
        LNV_CHECK(saw_save);
        LNV_CHECK(saw_find);
    }

    /* NB12: submit highlight span landing mid-codepoint in "保存文件" -> must reject LNV_ERR_INVALID_ARGUMENT. */
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    ctx.ui = e.ui; ctx.pal = pal;
    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = "@"; pd.query = rv430_nb11_query_cb_; pd.execute = rv430_b8_exec_cb_; pd.user = &ctx;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@x"));
    (void)pn;
    {
        /* Open a direct query and check invalid span. */
        LnvUiNode_ *pnode = lnv_ui_get_node_(e.ui, pal);
        /* Use a helper query check via add_provider + direct submit inside a query callback?
         * Even cleaner: use a global/static test hook? Actually test_workbench_p4 includes ui_internal.h,
         * wait let's just register a second provider "#" with bad span submission. */
        (void)pnode;
    }
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static LnvResult g_nb12_rc_ = LNV_OK;
static void rv430_nb12_bad_span_q_(void *user, LnvPaletteQuery *q)
{
    Rv430Nb11Ctx_ *c = (Rv430Nb11Ctx_ *)user;
    LnvTextByteSpan bad;
    LnvPaletteItem it;
    bool acc = false;
    bad.start = 1u; /* mid-codepoint inside 3-byte '保' */
    bad.len = 2u;
    memset(&it, 0, sizeof(it));
    it.item_id = 1u;
    it.label_utf8 = "\xE4\xBF\x9D\xE5\xAD\x98"; /* 保存 */
    it.highlights = &bad;
    it.highlight_count = 1u;
    it.enabled = true;
    g_nb12_rc_ = lnv_command_palette_submit_results(c->ui, c->pal, q, &it, 1u, true, &acc);
}

static void test_rv430_nb12_reject_mid_codepoint_span(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u;
    Rv430Nb11Ctx_ ctx;

    g_nb12_rc_ = LNV_OK;
    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    ctx.ui = e.ui; ctx.pal = pal;
    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = "#"; pd.query = rv430_nb12_bad_span_q_; pd.execute = rv430_b8_exec_cb_; pd.user = &ctx;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "#a"));
    LNV_CHECK(g_nb12_rc_ == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

typedef struct Rv430SemLog_ {
    uint32_t focus_events;
    LnvSemanticId last_focus;
} Rv430SemLog_;

static void rv430_sem_obs_(LnvUi *ui, const LnvSemanticEvent *evs, uint32_t count, void *user)
{
    Rv430SemLog_ *log = (Rv430SemLog_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (evs[i].kind == LNV_SEM_EVENT_FOCUS_CHANGED) {
            log->focus_events++;
            log->last_focus = evs[i].id;
        }
    }
}

static void test_rv430_b10_virtual_children_and_focus(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c[5];
    LnvCommandDesc cd;
    LnvSemanticId ids[16];
    uint32_t sc, i;
    Rv430SemLog_ slog;
    LnvRect pb;
    LnvSemanticId hit;
    LnvSemanticInfo info;

    LNV_REQUIRE(wb4_env_init_(&e));
    memset(&slog, 0, sizeof(slog));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(e.ui, rv430_sem_obs_, &slog));

    for (i = 0u; i < 5u; ++i) {
        char nm[32], lb[32];
        (void)snprintf(nm, sizeof(nm), "b10.c.%u", (unsigned)i);
        (void)snprintf(lb, sizeof(lb), "Item %u", (unsigned)i);
        cd = lnv_command_desc_default();
        cd.name = nm; cd.label = lb; cd.execute = wb4_noop_exec_;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c[i]) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);

    sc = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 16u);
    /* input_tf + 5 virtual result rows = 6 semantic children. */
    LNV_CHECK_EQ_U64(sc, 6u);

    slog.focus_events = 0u;
    wb4_key_(e.ui, LNV_KEY_DOWN, 0u, 40 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 44 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_DOWN, 0u, 48 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 52 * LNV_NS_PER_MS);
    LNV_CHECK(slog.focus_events >= 1u);
    LNV_CHECK_EQ_U64(slog.last_focus.sub_id, 3u); /* 0-based idx 2 -> sub_id 3 */

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 3u), &info));
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Item 2") == 0);
    LNV_CHECK((info.base.states & LNV_SEM_STATE_SELECTED) != 0u);

    /* Hit test on row 1 returns virtual sub_id == 2. */
    pb = lnv_node_window_bounds(e.ui, pal);
    hit = lnv_ui_semantic_hit_test(e.ui, lnv_vec2(pb.x + pb.w * 0.5f, pb.y + 45.0f + 34.0f + 17.0f));
    LNV_CHECK_EQ_U64(hit.node.id, pal.id);
    LNV_CHECK_EQ_U64(hit.sub_id, 2u);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

typedef struct Rv430B11Ctx_ {
    LnvUi *ui;
    LnvNode pal;
    LnvPaletteQuery *last_q;
    uint64_t exec_id;
    size_t last_q_len;
    char last_q_text[LNV_PALETTE_MAX_QUERY_BYTES + 1u];
} Rv430B11Ctx_;

static void rv430_b11_q_cb_(void *user, LnvPaletteQuery *q)
{
    Rv430B11Ctx_ *c = (Rv430B11Ctx_ *)user;
    const char *txt;
    size_t len = 0u;
    if (c->last_q != NULL) lnv_palette_query_release(c->last_q);
    lnv_palette_query_retain(q);
    c->last_q = q;
    txt = lnv_palette_query_text(q, &len);
    c->last_q_len = len;
    if (len > LNV_PALETTE_MAX_QUERY_BYTES) len = LNV_PALETTE_MAX_QUERY_BYTES;
    if (len > 0u) memcpy(c->last_q_text, txt, len);
    c->last_q_text[len] = '\0';
}

static void rv430_b11_exec_cb_(void *user, uint64_t item_id)
{
    Rv430B11Ctx_ *c = (Rv430B11Ctx_ *)user;
    c->exec_id = item_id;
}

/* Memory runs out in the refresh that a changed command causes while a provider's results are in the list. */
static void test_mixed_refresh_oom(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u;
    Rv430B11Ctx_ ctx;
    LnvPaletteItem it[3];
    LnvCommand c = {0u};
    LnvCommandDesc cd = lnv_command_desc_default();
    LnvSemanticId ids[8];
    bool acc = false;
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    LNV_REQUIRE(wb4_env_init_(&e));
    cd.name = "mix.cmd"; cd.label = "Built in"; cd.execute = wb4_noop_exec_;
    LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    ctx.ui = e.ui; ctx.pal = pal;
    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = ""; pd.query = rv430_b11_q_cb_; pd.execute = rv430_b11_exec_cb_; pd.user = &ctx;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    memset(it, 0, sizeof(it));
    it[0].item_id = 1u; it[0].label_utf8 = "first";  it[0].enabled = true;
    it[1].item_id = 2u; it[1].label_utf8 = "second"; it[1].enabled = true;
    it[2].item_id = 3u; it[2].label_utf8 = "third";  it[2].enabled = true;
    for (i = 0u; i < 40u; ++i) {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        int64_t t = (int64_t)(i + 1u) * 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, ctx.last_q, it, 3u, true, &acc));
        LNV_CHECK(acc);
        wb4_pump_(e.ui, t);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 8u), 5u); /* field, 4 rows */
        lnv_ui_command_set_enabled(e.ui, c, (i & 1u) != 0u);
        fi.width = 800.0f; fi.height = 600.0f; fi.content_scale = 1.0f; fi.time_ns = t + 50 * LNV_NS_PER_MS;
        lnv_tracking_allocator_fail_after(&e.tr, (int64_t)i);
        (void)lnv_ui_begin_frame(e.ui, &fi);
        (void)lnv_ui_update(e.ui);
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
        wb4_pump_(e.ui, t + 60 * LNV_NS_PER_MS);
    }
    if (ctx.last_q != NULL) lnv_palette_query_release(ctx.last_q);
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static bool rv430_is_valid_utf8_(const char *s, size_t len)
{
    size_t i = 0u;
    while (i < len) {
        unsigned char b0 = (unsigned char)s[i];
        if (b0 < 0x80u) { i++; continue; }
        if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1u >= len || (((unsigned char)s[i + 1u]) & 0xC0u) != 0x80u) return false;
            i += 2u; continue;
        }
        if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2u >= len || (((unsigned char)s[i + 1u]) & 0xC0u) != 0x80u ||
                (((unsigned char)s[i + 2u]) & 0xC0u) != 0x80u) return false;
            i += 3u; continue;
        }
        if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3u >= len || (((unsigned char)s[i + 1u]) & 0xC0u) != 0x80u ||
                (((unsigned char)s[i + 2u]) & 0xC0u) != 0x80u ||
                (((unsigned char)s[i + 3u]) & 0xC0u) != 0x80u) return false;
            i += 4u; continue;
        }
        return false;
    }
    return true;
}

static void test_rv430_b11_async_selection_score_searching_utf8_trunc(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u;
    Rv430B11Ctx_ ctx;
    LnvPaletteItem b1[4], b2[5];
    bool acc = false;
    LnvSemanticInfo si;
    char cjk_long[257];
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    ctx.ui = e.ui; ctx.pal = pal;
    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = "@"; pd.query = rv430_b11_q_cb_; pd.execute = rv430_b11_exec_cb_; pd.user = &ctx;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@"));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    /* 1. Before any results arrive (is_final == false), empty text must be "Searching…" (not "No matching commands"). */
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(pal), &si));
    LNV_CHECK(si.base.value_text != NULL && strstr(si.base.value_text, "Searching") != NULL);

    /* 2. Submit out-of-order scores (1, 100, 50, 50) -> stable descending: high(2), midA(3), midB(4), low(1). */
    memset(b1, 0, sizeof(b1));
    b1[0].item_id = 1u; b1[0].label_utf8 = "low";  b1[0].score = 1;   b1[0].enabled = true;
    b1[1].item_id = 2u; b1[1].label_utf8 = "high"; b1[1].score = 100; b1[1].enabled = true;
    b1[2].item_id = 3u; b1[2].label_utf8 = "midA"; b1[2].score = 50;  b1[2].enabled = true;
    b1[3].item_id = 4u; b1[3].label_utf8 = "midB"; b1[3].score = 50;  b1[3].enabled = true;
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, ctx.last_q, b1, 4u, false, &acc));
    LNV_CHECK(acc);
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "high") == 0);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 2u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "midA") == 0);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 3u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "midB") == 0);

    /* 3. Move selection to midA (item_id = 3), submit final batch adding top(5, score=200) ->
     *    selection MUST stay on item_id=3 ("midA") and Enter MUST execute 3! */
    wb4_key_(e.ui, LNV_KEY_DOWN, 0u, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    memset(b2, 0, sizeof(b2));
    b2[0] = b1[0]; b2[1] = b1[1]; b2[2] = b1[2]; b2[3] = b1[3];
    b2[4].item_id = 5u; b2[4].label_utf8 = "top"; b2[4].score = 200; b2[4].enabled = true;
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, ctx.last_q, b2, 5u, true, &acc));
    LNV_CHECK(acc);
    wb4_pump_(e.ui, 52 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, 56 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 60 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(ctx.exec_id, 3u);

    /* 4. Over-256B UTF-8 query with 3-byte CJK chars must truncate on codepoint boundary (valid UTF-8). */
    cjk_long[0] = '@';
    for (i = 0u; i < 85u; ++i) {
        cjk_long[1u + i * 3u + 0u] = (char)0xE4u;
        cjk_long[1u + i * 3u + 1u] = (char)0xB8u;
        cjk_long[1u + i * 3u + 2u] = (char)0xADu;
    }
    cjk_long[256] = '\0';
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, cjk_long));
    wb4_pump_(e.ui, 64 * LNV_NS_PER_MS);
    wb4_text_(e.ui, "\xE6\x96\x87", 68 * LNV_NS_PER_MS); /* push past 256 bytes */
    wb4_pump_(e.ui, 72 * LNV_NS_PER_MS);
    LNV_CHECK(rv430_is_valid_utf8_(ctx.last_q_text, ctx.last_q_len));
    LNV_CHECK(ctx.last_q_len % 3u == 0u);

    if (ctx.last_q != NULL) lnv_palette_query_release(ctx.last_q);
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_nb4_command_change_refreshes_open_palette(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    uint32_t exec_cnt = 0u;
    LnvSemanticInfo si;

    LNV_REQUIRE(wb4_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.name = "nb4.cmd"; cd.label = "Old Name"; cd.execute = wb4_count_exec_; cd.user = &exec_cnt;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
    lnv_ui_command_set_enabled(e.ui, c, false);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    lnv_ui_command_set_enabled(e.ui, c, true);
    LNV_CHECK_OK(lnv_ui_command_set_label(e.ui, c, "New Name"));
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "New Name") == 0);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);

    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_cnt, 1u);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_nb5_open_from_toolbar_inherits_editor_scope(void)
{
    Wb4Env_ e;
    LnvNode col = {0u}, ed = {0u}, tb = {0u}, pal = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc ti;
    LnvSemanticInfo si;

    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));

    cd = lnv_command_desc_default();
    cd.name = "ed.magic"; cd.label = "Editor Magic"; cd.scope = ed; cd.execute = wb4_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
    memset(&ti, 0, sizeof(ti));
    ti.kind = LNV_TOOLBAR_ITEM_COMMAND; ti.command_name = "ed.magic";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &ti, 1u));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(e.ui, ed, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "magic"));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Editor Magic") == 0);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void rv430_nb6_mixed_q_cb_(void *user, LnvPaletteQuery *q)
{
    Rv430Nb11Ctx_ *c = (Rv430Nb11Ctx_ *)user;
    LnvPaletteItem it;
    bool acc = false;
    memset(&it, 0, sizeof(it));
    it.item_id = 777u; it.label_utf8 = "Custom Mixed Item"; it.score = 100000000; it.enabled = true;
    (void)lnv_command_palette_submit_results(c->ui, c->pal, q, &it, 1u, true, &acc);
}

static void test_rv430_nb6_empty_prefix_merges_with_builtins(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvPaletteProviderDesc pd;
    LnvPaletteProviderId pid = 0u;
    Rv430Nb11Ctx_ ctx;
    LnvSemanticId ids[8];
    uint32_t sc, i;
    bool saw_builtin = false, saw_custom = false;

    LNV_REQUIRE(wb4_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.name = "nb6.save"; cd.label = "Save File"; cd.execute = wb4_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    ctx.ui = e.ui; ctx.pal = pal;
    pd = lnv_palette_provider_desc_default();
    pd.prefix_utf8 = ""; pd.query = rv430_nb6_mixed_q_cb_; pd.execute = rv430_b8_exec_cb_; pd.user = &ctx;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);

    sc = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 8u);
    for (i = 0u; i < sc; ++i) {
        LnvSemanticInfo si = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(e.ui, ids[i], &si) == LNV_OK && si.base.name != NULL) {
            if (strcmp(si.base.name, "Save File") == 0) saw_builtin = true;
            if (strcmp(si.base.name, "Custom Mixed Item") == 0) saw_custom = true;
        }
    }
    LNV_CHECK(saw_builtin);
    LNV_CHECK(saw_custom);

    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void rv430_b12_tag_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    uint64_t *out = (uint64_t *)user;
    LNV_UNUSED(ui);
    *out = cmd.id;
}

static void test_rv430_b12_interactions_and_edge_cases(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c[260];
    LnvCommandDesc cd;
    uint64_t last_cmd = 0u;
    uint32_t i;
    LnvSemanticInfo si0, si1, si_end;
    LnvRect pb;
    LnvEvent wev, tev;
    LnvPaletteProviderDesc pd1, pd2;
    LnvPaletteProviderId pid1 = 0u, pid2 = 0u;
    Rv430B11Ctx_ p1, p2;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    memset(&p1, 0, sizeof(p1));
    memset(&p2, 0, sizeof(p2));
    LNV_REQUIRE(wb4_env_init_(&e));

    /* Register 260 commands; put exact "ExactBest" at index 250 (>200) to prove top-K keeps it! */
    for (i = 0u; i < 260u; ++i) {
        char nm[32], lb[48];
        (void)snprintf(nm, sizeof(nm), "b12.c.%03u", (unsigned)i);
        if (i == 250u) {
            (void)snprintf(lb, sizeof(lb), "ExactBest");
        } else {
            (void)snprintf(lb, sizeof(lb), "E x a c t %03u Filler", (unsigned)i);
        }
        cd = lnv_command_desc_default();
        cd.name = nm; cd.label = lb; cd.execute = rv430_b12_tag_exec_; cd.user = &last_cmd;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c[i]) == LNV_OK);
    }

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);

    /* 1. Top-K >200 keeps index 250 ("ExactBest") at row 0 for query "Exact". */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "Exact"));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    LNV_CHECK(si0.base.name != NULL && strcmp(si0.base.name, "ExactBest") == 0);

    /* 2. Up from index 0 wraps to last item (index 199 -> sub_id 200). */
    wb4_key_(e.ui, LNV_KEY_UP, 0u, 36 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
    si_end = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 200u), &si_end));
    LNV_CHECK((si_end.base.states & LNV_SEM_STATE_SELECTED) != 0u);
    /* Selection scrolled into view inside palette bounds. */
    pb = lnv_node_window_bounds(e.ui, pal);
    LNV_CHECK(si_end.bounds_dip.y + si_end.bounds_dip.h <= pb.y + pb.h + 1.0f);

    /* 3. Back to top, PageDown advances > 1 row. */
    wb4_key_(e.ui, LNV_KEY_HOME, LNV_MOD_CTRL, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_PAGEDOWN, 0u, 52 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 56 * LNV_NS_PER_MS);
    {
        LnvSemanticInfo s1 = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 2u), &s1));
        LNV_CHECK((s1.base.states & LNV_SEM_STATE_SELECTED) == 0u);
        LNV_CHECK((lnv_ui_semantic_focused(e.ui).sub_id) > 2u);
    }

    /* 4. Mouse wheel scrolls list (row 0 shifts upward). */
    wb4_key_(e.ui, LNV_KEY_HOME, LNV_MOD_CTRL, 60 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 64 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    memset(&wev, 0, sizeof(wev));
    wev.type = LNV_EVENT_POINTER_WHEEL;
    wev.timestamp_ns = 68 * LNV_NS_PER_MS;
    wev.u.pointer.x = pb.x + pb.w * 0.5f;
    wev.u.pointer.y = pb.y + 80.0f;
    wev.u.pointer.wheel_y = -2.0f;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &wev));
    wb4_pump_(e.ui, 72 * LNV_NS_PER_MS);
    si1 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si1));
    LNV_CHECK_NEAR(si1.bounds_dip.y, si0.bounds_dip.y - 96.0f, 0.5f); /* RFC-0037: 48 for a notch */
    wev.u.pointer.wheel_y = -7.0f; /* a touchpad: as far as the fingers */
    wev.u.pointer.wheel_unit_dip = 1.0f;
    wev.u.pointer.wheel_flags = LNV_WHEEL_PRECISE;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &wev));
    wb4_pump_(e.ui, 74 * LNV_NS_PER_MS);
    si1 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si1));
    LNV_CHECK_NEAR(si1.bounds_dip.y, si0.bounds_dip.y - 103.0f, 0.5f);

    /* 5. IME composing lets Down/Enter pass through without moving selection or executing. */
    wb4_key_(e.ui, LNV_KEY_HOME, LNV_MOD_CTRL, 76 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 80 * LNV_NS_PER_MS);
    memset(&tev, 0, sizeof(tev));
    tev.type = LNV_EVENT_TEXT_EDITING;
    tev.timestamp_ns = 84 * LNV_NS_PER_MS;
    tev.u.editing.text = "a";
    tev.u.editing.cursor = 1;
    tev.u.editing.selection_length = 0;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &tev));
    wb4_key_(e.ui, LNV_KEY_DOWN, 0u, 88 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, 90 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 92 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(last_cmd, 0u);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 1u);
    tev.u.editing.text = "";
    tev.u.editing.cursor = 0;
    tev.u.editing.selection_length = 0;
    tev.timestamp_ns = 94 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &tev));
    wb4_pump_(e.ui, 96 * LNV_NS_PER_MS);

    /* 6. Click exact row 0 executes index 250 ("ExactBest"), NOT row 1! */
    wb4_key_(e.ui, LNV_KEY_HOME, LNV_MOD_CTRL, 98 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 100 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si0.bounds_dip.x + 20.0f, si0.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 102 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si0.bounds_dip.x + 20.0f, si0.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 104 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 106 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(last_cmd, c[250].id);

    /* 7. Small viewport clamps height cleanly inside window. */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    fi.width = 400.0f; fi.height = 140.0f; fi.content_scale = 1.0f; fi.time_ns = 110 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    pb = lnv_node_window_bounds(e.ui, pal);
    LNV_CHECK(pb.y >= 0.0f && pb.y + pb.h <= 140.5f);
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));

    /* 8. Longest prefix wins ("@@" beats "@"); Escape & remove_provider cancel active query! */
    p1.ui = e.ui; p1.pal = pal;
    p2.ui = e.ui; p2.pal = pal;
    pd1 = lnv_palette_provider_desc_default();
    pd1.prefix_utf8 = "@"; pd1.query = rv430_b11_q_cb_; pd1.execute = rv430_b11_exec_cb_; pd1.user = &p1;
    pd2 = lnv_palette_provider_desc_default();
    pd2.prefix_utf8 = "@@"; pd2.query = rv430_b11_q_cb_; pd2.execute = rv430_b11_exec_cb_; pd2.user = &p2;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd1, &pid1));
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd2, &pid2));

    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@@sym"));
    wb4_pump_(e.ui, 120 * LNV_NS_PER_MS);
    LNV_CHECK(p1.last_q == NULL);
    LNV_REQUIRE(p2.last_q != NULL);
    LNV_CHECK(strcmp(p2.last_q_text, "sym") == 0);
    LNV_CHECK(!lnv_palette_query_is_cancelled(p2.last_q));
    wb4_key_(e.ui, LNV_KEY_ESCAPE, 0u, 124 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 128 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_palette_query_is_cancelled(p2.last_q));

    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@@sym2"));
    wb4_pump_(e.ui, 132 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_palette_query_is_cancelled(p2.last_q));
    lnv_command_palette_remove_provider(e.ui, pal, pid2);
    LNV_CHECK(lnv_palette_query_is_cancelled(p2.last_q));

    if (p1.last_q != NULL) lnv_palette_query_release(p1.last_q);
    if (p2.last_q != NULL) lnv_palette_query_release(p2.last_q);
    LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void test_rv430_b12_visual_elements(void)
{
    Wb4Env_ e;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_sz = 0u;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode pal = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvKeyChord ch;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    const uint32_t W = 640u, H = 220u;
    const uint32_t PITCH = (W * 4u + 255u) & ~255u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvRender2DTarget tgt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t *raw = NULL;
    LnvRect pb;
    uint8_t bg[3];
    uint32_t x, y, bar_px = 0u, icon_px = 0u, sc_px = 0u, hl_px = 0u, det_px = 0u;

    LNV_REQUIRE(wb4_env_init_(&e));
    gd.backend = LNV_GPU_BACKEND_D3D11;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(e.ctx, &gd, &dev) != LNV_OK) {
        wb4_env_destroy_(&e);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(e.ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src)); memset(&fcd, 0, sizeof(fcd));
        src.data = (const uint8_t *)ttf; src.data_size = ttf_sz;
        fcd.size = (uint32_t)sizeof(fcd); fcd.sources = &src; fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }
    ud.render2d = r2d; ud.text = te; ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    cd = lnv_command_desc_default();
    cd.name = "vis.save"; cd.label = "Save File"; cd.category = "FileCat"; cd.icon_name = "check";
    cd.execute = wb4_noop_exec_;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c) == LNV_OK);
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'s'; ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(ui, "vis.save", &ch, 1u));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, "Save"));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.clear_color = lnv_color8(24u, 26u, 32u, 255u); tgt.content_scale = 1.0f; tgt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    raw = (uint8_t *)malloc((size_t)PITCH * H);
    LNV_REQUIRE(raw != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)PITCH * H) == LNV_OK);

    pb = lnv_node_window_bounds(ui, pal);
    /* Sample unselected palette interior background. */
    bg[0] = raw[(size_t)((uint32_t)pb.y + 84u) * PITCH + (size_t)((uint32_t)(pb.x + pb.w * 0.5f)) * 4u + 0u];
    bg[1] = raw[(size_t)((uint32_t)pb.y + 84u) * PITCH + (size_t)((uint32_t)(pb.x + pb.w * 0.5f)) * 4u + 1u];
    bg[2] = raw[(size_t)((uint32_t)pb.y + 84u) * PITCH + (size_t)((uint32_t)(pb.x + pb.w * 0.5f)) * 4u + 2u];
    /* Row 0 spans y=[pb.y+46, pb.y+78]. */
    for (y = (uint32_t)pb.y + 48u; y < (uint32_t)pb.y + 76u && y < H; ++y) {
        /* 1. Left selection accent bar x=[pb.x+5, pb.x+8]. */
        for (x = (uint32_t)pb.x + 5u; x < (uint32_t)pb.x + 8u; ++x) {
            const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
            if ((int)p[2] - (int)p[0] > 60) bar_px++;
        }
        /* 2. Icon box x=[pb.x+15, pb.x+31]. */
        for (x = (uint32_t)pb.x + 15u; x < (uint32_t)pb.x + 31u; ++x) {
            const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) + abs((int)p[2] - (int)bg[2]) > 70) icon_px++;
        }
        /* 3. Highlight tint on matched "Save" x=[pb.x+39, pb.x+80]. */
        for (x = (uint32_t)pb.x + 39u; x < (uint32_t)pb.x + 80u; ++x) {
            const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
            if ((int)p[2] - (int)p[0] > 40) hl_px++;
        }
        /* 4. Detail text ("FileCat") x=[pb.x+95, pb.x+180]. */
        for (x = (uint32_t)pb.x + 95u; x < (uint32_t)pb.x + 180u; ++x) {
            const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) + abs((int)p[2] - (int)bg[2]) > 80) det_px++;
        }
        /* 5. Shortcut ("Ctrl+S") right edge x=[pb.x+pb.w-80, pb.x+pb.w-12]. */
        for (x = (uint32_t)(pb.x + pb.w) - 80u; x < (uint32_t)(pb.x + pb.w) - 12u; ++x) {
            const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) + abs((int)p[2] - (int)bg[2]) > 80) sc_px++;
        }
    }
    LNV_CHECK(bar_px > 10u);
    LNV_CHECK(icon_px > 5u);
    LNV_CHECK(hl_px > 40u);
    LNV_CHECK(det_px > 10u);
    LNV_CHECK(sc_px > 10u);

    free(raw);
    LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
    lnv_node_destroy(ui, pal);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb4_env_destroy_(&e);
}

/* rv430b B1: typing a new query must reset selection to row 0 (never keep old query's top item). */
static void test_rv430b_typing_resets_selection_to_top(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand c_find = {0u}, c_fif = {0u}, c_save = {0u}, c_sall = {0u}, c_sas = {0u};
    LnvCommandDesc cd;
    uint64_t exec_id = 0u;
    LnvEvent tev;

    LNV_REQUIRE(wb4_env_init_(&e));
    cd = lnv_command_desc_default(); cd.execute = rv430_b12_tag_exec_; cd.user = &exec_id;
    cd.name = "b1.find"; cd.label = "Find"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_find));
    cd.name = "b1.fif"; cd.label = "Find in Files"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_fif));
    cd.name = "b1.save"; cd.label = "Save"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_save));
    cd.name = "b1.sall"; cd.label = "Save All"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_sall));
    cd.name = "b1.sas"; cd.label = "Save As..."; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_sas));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);

    /* Case 1: open "find", type " in", press Enter -> must execute "Find in Files", NOT "Find". */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "find"));
    wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
    memset(&tev, 0, sizeof(tev));
    tev.type = LNV_EVENT_TEXT_INPUT; tev.timestamp_ns = 28 * LNV_NS_PER_MS;
    tev.u.text.text = " in";
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &tev));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, 36 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_id, c_fif.id);

    /* Case 2: open "save", type " a", press Enter -> must execute "Save All", NOT "Save". */
    exec_id = 0u;
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "save"));
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    tev.timestamp_ns = 52 * LNV_NS_PER_MS;
    tev.u.text.text = " a";
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &tev));
    wb4_pump_(e.ui, 56 * LNV_NS_PER_MS);
    wb4_key_(e.ui, LNV_KEY_RETURN, 0u, 60 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(exec_id, c_sall.id);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void rv430b_empty_q_cb_(void *user, LnvPaletteQuery *q)
{
    LNV_UNUSED(user);
    LNV_UNUSED(q);
}

static void rv430b_mixed_10_q_cb_(void *user, LnvPaletteQuery *q)
{
    Rv430Nb11Ctx_ *c = (Rv430Nb11Ctx_ *)user;
    LnvPaletteItem items[10];
    uint32_t i;
    bool acc = false;
    static const char *k_lbl[10] = {
        "PItem0", "PItem1", "PItem2", "PItem3", "PItem4",
        "PItem5", "PItem6", "PItem7", "PItem8", "PItem9"
    };
    memset(items, 0, sizeof(items));
    for (i = 0u; i < 10u; ++i) {
        items[i].item_id = 9000u + (uint64_t)i;
        items[i].label_utf8 = k_lbl[i];
        items[i].score = 100; /* low score: must survive via 50-slot provider reserve */
        items[i].enabled = true;
    }
    (void)lnv_command_palette_submit_results(c->ui, c->pal, q, items, 10u, true, &acc);
}

/* rv430b 2.1, 2.2, 2.4, 2.7 */
static void test_rv430b_cmd_refresh_preserves_scroll_and_coalesces(void)
{
    /* 2.1 & 2.2: Down to row 26, toggle many commands -> stays scrolled on row 26, coalesced next frame. */
    {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvCommand c[80];
        LnvCommandDesc cd;
        uint64_t exec_id = 0u;
        uint32_t i;
        LnvSemanticId sel_id;
        LnvSemanticInfo si;
        LnvRect pb;
        LNV_REQUIRE(wb4_env_init_(&e));
        for (i = 0u; i < 80u; ++i) {
            char nm[32], lb[32];
            (void)snprintf(nm, sizeof(nm), "sc.%02u", (unsigned)i);
            (void)snprintf(lb, sizeof(lb), "Cmd %02u", (unsigned)i);
            cd = lnv_command_desc_default(); cd.name = nm; cd.label = lb;
            cd.execute = rv430_b12_tag_exec_; cd.user = &exec_id;
            LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c[i]));
        }
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
        for (i = 0u; i < 25u; ++i) {
            wb4_key_(e.ui, LNV_KEY_DOWN, 0u, (int64_t)(28u + i) * LNV_NS_PER_MS);
        }
        wb4_pump_(e.ui, 60 * LNV_NS_PER_MS);
        sel_id = lnv_ui_semantic_focused(e.ui);
        LNV_CHECK_EQ_U64(sel_id.sub_id, 26u);

        /* Disable unrelated commands while open; refresh coalesces into next frame and keeps row 26 visible. */
        for (i = 60u; i < 80u; ++i) {
            lnv_ui_command_set_enabled(e.ui, c[i], false);
        }
        wb4_pump_(e.ui, 80 * LNV_NS_PER_MS);
        sel_id = lnv_ui_semantic_focused(e.ui);
        LNV_CHECK_EQ_U64(sel_id.sub_id, 26u);
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, sel_id, &si));
        pb = lnv_node_window_bounds(e.ui, pal);
        LNV_CHECK(si.bounds_dip.y >= pb.y + 40.0f && si.bounds_dip.y + si.bounds_dip.h <= pb.y + pb.h + 1.0f);

        /* 2.7: press row 26, shift list by inserting a higher-rank command before release -> must NOT exec wrong cmd. */
        {
            LnvCommand top_cmd = {0u};
            LnvCommandDesc tcd = lnv_command_desc_default();
            wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
                     LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 84 * LNV_NS_PER_MS);
            wb4_pump_(e.ui, 86 * LNV_NS_PER_MS);
            tcd.name = "a.top"; tcd.label = "A"; tcd.execute = rv430_b12_tag_exec_; tcd.user = &exec_id;
            LNV_CHECK_OK(lnv_ui_command_create(e.ui, &tcd, &top_cmd));
            wb4_pump_(e.ui, 90 * LNV_NS_PER_MS);
            wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
                     LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 94 * LNV_NS_PER_MS);
            wb4_pump_(e.ui, 98 * LNV_NS_PER_MS);
            LNV_CHECK_EQ_U64(exec_id, 0u);
        }

        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }

    /* 2.4: mixed mode, destroy the last matching built-in command -> list clears cleanly. */
    {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvCommand c = {0u};
        LnvCommandDesc cd;
        LnvPaletteProviderDesc pd;
        LnvPaletteProviderId pid = 0u;
        LnvSemanticId ids[4];
        LNV_REQUIRE(wb4_env_init_(&e));
        cd = lnv_command_desc_default(); cd.name = "mx.only"; cd.label = "OnlyOne"; cd.execute = wb4_noop_exec_;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        pd = lnv_palette_provider_desc_default();
        pd.prefix_utf8 = ""; pd.query = rv430b_empty_q_cb_; pd.execute = rv430_b8_exec_cb_;
        LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 4u), 2u); /* input_tf + 1 row */
        lnv_ui_command_destroy(e.ui, c);
        wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 4u), 1u); /* input_tf only */
        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }
}

typedef struct Rv430bCloseOnLost_ {
    LnvUi *ui;
    LnvNode pal;
    uint32_t calls;
} Rv430bCloseOnLost_;

static void rv430b_close_on_lost_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Rv430bCloseOnLost_ *c = (Rv430bCloseOnLost_ *)user;
    LNV_UNUSED(ev);
    if (c->calls++ == 0u) {
        (void)lnv_command_palette_close(ui, c->pal);
    }
}

/* rv430b 2.3, 2.5, 2.6 */
static void test_rv430b_mixed_provider_reserve_and_open_reentry(void)
{
    /* 2.3: 250 built-ins + prefix "" provider returning 10 items with score=100 -> all 10 kept. */
    {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvCommand c;
        LnvCommandDesc cd;
        LnvPaletteProviderDesc pd;
        LnvPaletteProviderId pid = 0u;
        Rv430Nb11Ctx_ ctx;
        uint32_t i, pfound = 0u;
        LnvSemanticId ids[210];
        uint32_t sc;

        LNV_REQUIRE(wb4_env_init_(&e));
        for (i = 0u; i < 250u; ++i) {
            char nm[32], lb[32];
            (void)snprintf(nm, sizeof(nm), "mx250.%03u", (unsigned)i);
            (void)snprintf(lb, sizeof(lb), "Builtin %03u", (unsigned)i);
            cd = lnv_command_desc_default(); cd.name = nm; cd.label = lb; cd.execute = wb4_noop_exec_;
            LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
        }
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        ctx.ui = e.ui; ctx.pal = pal;
        pd = lnv_palette_provider_desc_default();
        pd.prefix_utf8 = ""; pd.query = rv430b_mixed_10_q_cb_; pd.execute = rv430_b8_exec_cb_; pd.user = &ctx;
        LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
        sc = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), ids, 210u);
        LNV_CHECK_EQ_U64(sc, LNV_PALETTE_MAX_RESULTS + 1u); /* input_tf + 200 rows */
        for (i = 0u; i < sc; ++i) {
            LnvSemanticInfo si = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(e.ui, ids[i], &si) == LNV_OK && si.base.name != NULL &&
                strncmp(si.base.name, "PItem", 5u) == 0) {
                pfound++;
            }
        }
        LNV_CHECK_EQ_U64(pfound, 10u);
        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }

    /* 2.5: FOCUS_LOST during open calls close() -> open must NOT leave is_open=true. */
    {
        Wb4Env_ e;
        LnvNode ed = {0u}, pal = {0u};
        Rv430bCloseOnLost_ cl;
        LNV_REQUIRE(wb4_env_init_(&e));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), ed));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(e.ui, ed, LNV_FOCUS_PROGRAM));
        memset(&cl, 0, sizeof(cl)); cl.ui = e.ui; cl.pal = pal;
        LNV_CHECK_OK(lnv_node_on(e.ui, ed, LNV_UI_EVENT_FOCUS_LOST, 0u, rv430b_close_on_lost_cb_, &cl, NULL));
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        LNV_CHECK_EQ_U64(cl.calls, 1u);
        LNV_CHECK(!lnv_uipop_is_open_(e.ui, pal));
        /* Subsequent open must succeed (not PRECONDITION "already open"). */
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        LNV_CHECK(lnv_uipop_is_open_(e.ui, pal));
        LNV_CHECK_OK(lnv_command_palette_close(e.ui, pal));
        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }

    /* 2.6: long query closed then reopened with "sa" must reset scroll_x so "sa" is visible on screen. */
    {
        Wb4Env_ e;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvTextEngine *te = NULL;
        LnvFontCollection *fc = NULL;
        void *ttf = NULL;
        size_t ttf_sz = 0u;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode pal = {0u};
        char long_q[120];
        LnvEvent tev;
        const uint32_t W = 320u, H = 180u, PITCH = 1280u;
        LnvGpuTextureDesc td;
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer rb = {0u};
        LnvRender2DTarget tgt;
        LnvCanvas *cv = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint8_t *raw = NULL;
        LnvRect pb;
        uint32_t x, y, ink_columns = 0u;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        memset(long_q, 'W', 100u); long_q[100u] = '\0';
        LNV_REQUIRE(wb4_env_init_(&e));
        gdd = ui_test_gpu_desc();
        if (lnv_gpu_device_create(e.ctx, &gdd, &dev) == LNV_OK) {
            LnvFontSource src;
            LnvFontCollectionDesc fcd;
            LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
            LNV_REQUIRE(lnv_text_engine_create(e.ctx, NULL, &te) == LNV_OK);
            ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_sz);
            LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
            memset(&src, 0, sizeof(src)); memset(&fcd, 0, sizeof(fcd));
            src.data = (const uint8_t *)ttf; src.data_size = ttf_sz;
            fcd.size = (uint32_t)sizeof(fcd); fcd.sources = &src; fcd.source_count = 1u;
            fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
            LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
            ud.render2d = r2d; ud.text = te; ud.fonts = fc;
            LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                            LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
            fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, ""));
            fi.time_ns = 24 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));
            memset(&tev, 0, sizeof(tev));
            tev.type = LNV_EVENT_TEXT_INPUT; tev.timestamp_ns = 28 * LNV_NS_PER_MS;
            tev.u.text.text = long_q;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &tev));
            fi.time_ns = 32 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));

            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
            LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
            bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
            LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
            /* Draw once so TextField computes scrolled scroll_x for the 100-'W' string. */
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            memset(&tgt, 0, sizeof(tgt));
            tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.load = LNV_GPU_LOAD_CLEAR;
            tgt.content_scale = 1.0f; tgt.time_ns = fi.time_ns;
            LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_draw(ui, cv));
            LNV_CHECK_OK(lnv_render2d_end(r2d, cv, NULL));
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

            LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
            fi.time_ns = 40 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, "sa"));
            fi.time_ns = 48 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));

            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            tgt.time_ns = fi.time_ns;
            LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_draw(ui, cv));
            LNV_CHECK_OK(lnv_render2d_end(r2d, cv, NULL));
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
            raw = (uint8_t *)malloc((size_t)PITCH * H);
            LNV_REQUIRE(raw != NULL);
            LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)PITCH * H) == LNV_OK);
            pb = lnv_node_window_bounds(ui, pal);
            /* "sa" is in the search box, not only the caret behind it, which is 2 columns wide at the most. */
            for (x = (uint32_t)pb.x + 14u; x < (uint32_t)pb.x + 56u && x < W; ++x) {
                for (y = (uint32_t)pb.y + 12u; y < (uint32_t)pb.y + 34u && y < H; ++y) {
                    const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
                    if (p[0] < 180u && p[1] < 180u && p[2] < 180u) {
                        ink_columns++;
                        break;
                    }
                }
            }
            free(raw);
            LNV_CHECK(ink_columns >= 8u);
            LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
            lnv_node_destroy(ui, pal);
            lnv_gpu_buffer_destroy(dev, rb);
            lnv_gpu_texture_destroy(dev, rt);
            lnv_ui_destroy(ui);
            lnv_font_collection_release(fc);
            lnv_text_engine_destroy(te);
            free(ttf);
            lnv_render2d_destroy(r2d);
            lnv_gpu_device_destroy(dev);
        }
        wb4_env_destroy_(&e);
    }
}

typedef struct Rv430bSemLog_ {
    uint32_t focus_events;
    uint32_t last_sub_id;
} Rv430bSemLog_;

static void rv430b_sem_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    Rv430bSemLog_ *log = (Rv430bSemLog_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_FOCUS_CHANGED && events[i].id.sub_id > 0u) {
            log->focus_events++;
            log->last_sub_id = events[i].id.sub_id;
        }
    }
}

static void rv430b_utf8_cap_cb_(void *user, LnvPaletteQuery *q)
{
    char *dst = (char *)user;
    size_t len = 0u;
    const char *txt = lnv_palette_query_text(q, &len);
    if (txt != NULL && len < 300u) {
        memcpy(dst, txt, len);
        dst[len] = '\0';
    }
}

/* rv430b section 3: close the 4 remaining mutation gaps (touch drag scrolls, "@x"+CJK truncates
 * on UTF-8 boundary, "Searching…" draws pixels, Down emits LNV_SEM_EVENT_FOCUS_CHANGED). */
static void test_rv430b_missed_mutations(void)
{
    /* 1. Touch drag > 8 DIP actually scrolls list (row 0 y shifts upward). */
    {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvCommand c;
        LnvCommandDesc cd;
        LnvSemanticInfo si0, si1;
        uint32_t i;
        LNV_REQUIRE(wb4_env_init_(&e));
        for (i = 0u; i < 40u; ++i) {
            char nm[24], lb[24];
            (void)snprintf(nm, sizeof(nm), "td.%02u", (unsigned)i);
            (void)snprintf(lb, sizeof(lb), "Row %02u", (unsigned)i);
            cd = lnv_command_desc_default(); cd.name = nm; cd.label = lb; cd.execute = wb4_noop_exec_;
            LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
        }
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
        si0 = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
        wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si0.bounds_dip.x + 30.0f, si0.bounds_dip.y + 80.0f,
                 LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 1u, 28 * LNV_NS_PER_MS);
        wb4_ptr_(e.ui, LNV_EVENT_POINTER_MOVE, si0.bounds_dip.x + 30.0f, si0.bounds_dip.y + 20.0f,
                 LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 1u, 32 * LNV_NS_PER_MS);
        wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si0.bounds_dip.x + 30.0f, si0.bounds_dip.y + 20.0f,
                 LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 1u, 36 * LNV_NS_PER_MS);
        wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
        si1 = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si1));
        LNV_CHECK(si1.bounds_dip.y < si0.bounds_dip.y - 20.0f);
        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }

    /* 2. Over-256B UTF-8 query starting with "@x" forces byte 256 mid-codepoint -> truncated cleanly. */
    {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvPaletteProviderDesc pd;
        LnvPaletteProviderId pid = 0u;
        char qin[300], qgot[300];
        size_t pos = 0u;
        uint32_t i;
        memset(qgot, 0, sizeof(qgot));
        qin[pos++] = '@';
        qin[pos++] = 'x';
        for (i = 0u; i < 90u; ++i) {
            qin[pos++] = (char)0xE4u;
            qin[pos++] = (char)0xB8u;
            qin[pos++] = (char)0xADu;
        }
        qin[pos] = '\0';
        LNV_REQUIRE(wb4_env_init_(&e));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        pd = lnv_palette_provider_desc_default();
        pd.prefix_utf8 = "@"; pd.query = rv430b_utf8_cap_cb_; pd.execute = rv430_b8_exec_cb_; pd.user = qgot;
        LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        wb4_pump_(e.ui, 20 * LNV_NS_PER_MS);
        wb4_text_(e.ui, qin, 22 * LNV_NS_PER_MS);
        wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
        {
            size_t gl = strlen(qgot);
            /* raw "@x" + 84*3 = 254B (since byte 256 splits the 85th CJK char) -> stripped query = 1 + 84*3 = 253B. */
            LNV_CHECK(gl == 253u && qgot[0] == 'x' && ((gl - 1u) % 3u) == 0u);
            LNV_CHECK(rv430_is_valid_utf8_(qgot, gl));
        }
        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }

    /* 3. "Searching…" empty state renders visible text pixels when !is_final && item_count == 0. */
    {
        Wb4Env_ e;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvTextEngine *te = NULL;
        LnvFontCollection *fc = NULL;
        void *ttf = NULL;
        size_t ttf_sz = 0u;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode pal = {0u};
        LnvPaletteProviderDesc pd;
        LnvPaletteProviderId pid = 0u;
        const uint32_t W = 400u, H = 180u, PITCH = 1792u;
        LnvGpuTextureDesc td;
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer rb = {0u};
        LnvRender2DTarget tgt;
        LnvCanvas *cv = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint8_t *raw = NULL;
        LnvRect pb;
        uint8_t bg[3];
        uint32_t x, y, ink_px = 0u;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        LNV_REQUIRE(wb4_env_init_(&e));
        gdd = ui_test_gpu_desc();
        if (lnv_gpu_device_create(e.ctx, &gdd, &dev) == LNV_OK) {
            LnvFontSource src;
            LnvFontCollectionDesc fcd;
            LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
            LNV_REQUIRE(lnv_text_engine_create(e.ctx, NULL, &te) == LNV_OK);
            ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_sz);
            LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
            memset(&src, 0, sizeof(src)); memset(&fcd, 0, sizeof(fcd));
            src.data = (const uint8_t *)ttf; src.data_size = ttf_sz;
            fcd.size = (uint32_t)sizeof(fcd); fcd.sources = &src; fcd.source_count = 1u;
            fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
            LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
            ud.render2d = r2d; ud.text = te; ud.fonts = fc;
            LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                            LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
            pd = lnv_palette_provider_desc_default();
            pd.prefix_utf8 = "@"; pd.query = rv430b_empty_q_cb_; pd.execute = rv430_b8_exec_cb_;
            LNV_CHECK_OK(lnv_command_palette_add_provider(ui, pal, &pd, &pid));
            fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, "@wait"));
            fi.time_ns = 32 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));

            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
            LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
            bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
            LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            memset(&tgt, 0, sizeof(tgt));
            tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.load = LNV_GPU_LOAD_CLEAR;
            tgt.clear_color = lnv_color8(24u, 26u, 32u, 255u); tgt.content_scale = 1.0f; tgt.time_ns = fi.time_ns;
            LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_draw(ui, cv));
            LNV_CHECK_OK(lnv_render2d_end(r2d, cv, NULL));
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
            raw = (uint8_t *)malloc((size_t)PITCH * H);
            LNV_REQUIRE(raw != NULL);
            LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)PITCH * H) == LNV_OK);
            pb = lnv_node_window_bounds(ui, pal);
            bg[0] = raw[(size_t)((uint32_t)pb.y + 50u) * PITCH + (size_t)((uint32_t)pb.x + 8u) * 4u + 0u];
            bg[1] = raw[(size_t)((uint32_t)pb.y + 50u) * PITCH + (size_t)((uint32_t)pb.x + 8u) * 4u + 1u];
            bg[2] = raw[(size_t)((uint32_t)pb.y + 50u) * PITCH + (size_t)((uint32_t)pb.x + 8u) * 4u + 2u];
            for (y = (uint32_t)pb.y + 52u; y < (uint32_t)(pb.y + pb.h) - 6u && y < H; ++y) {
                for (x = (uint32_t)pb.x + 12u; x < (uint32_t)(pb.x + pb.w) - 12u && x < W; ++x) {
                    const uint8_t *p = raw + (size_t)y * PITCH + (size_t)x * 4u;
                    if (abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) + abs((int)p[2] - (int)bg[2]) > 80) {
                        ink_px++;
                    }
                }
            }
            free(raw);
            LNV_CHECK(ink_px > 20u);
            LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
            lnv_node_destroy(ui, pal);
            lnv_gpu_buffer_destroy(dev, rb);
            lnv_gpu_texture_destroy(dev, rt);
            lnv_ui_destroy(ui);
            lnv_font_collection_release(fc);
            lnv_text_engine_destroy(te);
            free(ttf);
            lnv_render2d_destroy(r2d);
            lnv_gpu_device_destroy(dev);
        }
        wb4_env_destroy_(&e);
    }

    /* 4. Down key emits LNV_SEM_EVENT_FOCUS_CHANGED with sub_id == 2u. */
    {
        Wb4Env_ e;
        LnvNode pal = {0u};
        LnvCommand c1 = {0u}, c2 = {0u};
        LnvCommandDesc cd;
        Rv430bSemLog_ log;
        memset(&log, 0, sizeof(log));
        LNV_REQUIRE(wb4_env_init_(&e));
        LNV_CHECK_OK(lnv_ui_set_semantic_observer(e.ui, rv430b_sem_obs_, &log));
        cd = lnv_command_desc_default(); cd.execute = wb4_noop_exec_;
        cd.name = "ev.1"; cd.label = "One"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
        cd.name = "ev.2"; cd.label = "Two"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
        wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
        wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
        log.focus_events = 0u; log.last_sub_id = 0u;
        wb4_key_(e.ui, LNV_KEY_DOWN, 0u, 28 * LNV_NS_PER_MS);
        wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
        LNV_CHECK(log.focus_events >= 1u);
        LNV_CHECK_EQ_U64(log.last_sub_id, 2u);
        lnv_node_destroy(e.ui, pal);
        wb4_env_destroy_(&e);
    }
}

/* ---- KI-330: CommandPalette refresh must not break mouse click, same-frame click, touch drag, or wheel scroll ---- */

typedef struct Ki330ExecLog_ {
    uint64_t exec_id;
    uint32_t exec_count;
} Ki330ExecLog_;

static void ki330_exec_cmd_(LnvUi *ui, LnvCommand cmd, void *user)
{
    Ki330ExecLog_ *log = (Ki330ExecLog_ *)user;
    LNV_UNUSED(ui);
    log->exec_id = cmd.id;
    log->exec_count++;
}

static void ki330_make_cmds_(LnvUi *ui, LnvCommand *out, uint32_t n, Ki330ExecLog_ *log)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        char nm[32], lb[32];
        LnvCommandDesc cd = lnv_command_desc_default();
        (void)snprintf(nm, sizeof(nm), "k330.%02u", (unsigned)i);
        (void)snprintf(lb, sizeof(lb), "Item %02u", (unsigned)i);
        cd.name = nm;
        cd.label = lb;
        cd.execute = ki330_exec_cmd_;
        cd.user = log;
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &out[i]));
    }
}

/* Case 1: press on a row, refresh fires while held (row stays at same index) -> release executes it.
 * Also verify pressing a row that shifts away before release does NOT execute the wrong row. */
static void test_ki330_press_release_with_refresh(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand cmds[40];
    Ki330ExecLog_ log;
    LnvSemanticInfo si;
    LnvCommand extra = {0u};
    LnvCommandDesc xcd;
    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(wb4_env_init_(&e));
    ki330_make_cmds_(e.ui, cmds, 40u, &log);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    /* Press row 0 (Item 00). */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 30 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 34 * LNV_NS_PER_MS);
    /* Refresh with an unrelated command at the bottom (row 0 stays Item 00). */
    lnv_ui_command_set_enabled(e.ui, cmds[39], false);
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
    /* Release on row 0 -> MUST still execute cmds[0]. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(log.exec_id, cmds[0].id);

    /* Now reopen, press row 0 (Item 00), insert higher-ranked command above it -> release must NOT exec wrong cmd. */
    log.exec_id = 0u;
    log.exec_count = 0u;
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 60 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 64 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 68 * LNV_NS_PER_MS);
    xcd = lnv_command_desc_default();
    xcd.name = "a.top"; xcd.label = "A"; xcd.execute = ki330_exec_cmd_; xcd.user = &log;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &xcd, &extra));
    wb4_pump_(e.ui, 72 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 76 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(log.exec_count, 0u);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

/* Case 2: refresh and full click (DOWN+UP) in the same frame -> must execute the row seen BEFORE refresh. */
static void test_ki330_same_frame_click_and_refresh(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand cmds[20];
    LnvCommand top = {0u};
    LnvCommandDesc tcd;
    Ki330ExecLog_ log;
    LnvSemanticInfo si;
    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(wb4_env_init_(&e));
    ki330_make_cmds_(e.ui, cmds, 20u, &log);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    /* Same frame: insert higher-ranked command AND queue DOWN+UP on row 0. */
    tcd = lnv_command_desc_default();
    tcd.name = "a.jump"; tcd.label = "A"; tcd.execute = ki330_exec_cmd_; tcd.user = &log;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &tcd, &top));
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 28 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si.bounds_dip.x + 20.0f, si.bounds_dip.y + 17.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0u, 29 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(log.exec_id, cmds[0].id);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

/* Case 3: active touch drag scroll must keep scrolling across a refresh. */
static void test_ki330_touch_scroll_survives_refresh(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand cmds[40];
    Ki330ExecLog_ log;
    LnvSemanticInfo si0, si_after;
    float y_before, y_after;
    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(wb4_env_init_(&e));
    ki330_make_cmds_(e.ui, cmds, 40u, &log);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    /* Touch down & drag up 20 DIP to enter scroll mode. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, si0.bounds_dip.x + 20.0f, si0.bounds_dip.y + 120.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 28 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_MOVE, si0.bounds_dip.x + 20.0f, si0.bounds_dip.y + 100.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 32 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 36 * LNV_NS_PER_MS);
    si_after = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si_after));
    y_before = si_after.bounds_dip.y;
    /* Trigger refresh mid-drag. */
    lnv_ui_command_set_enabled(e.ui, cmds[39], false);
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
    /* Continue dragging up another 60 DIP -> list MUST keep scrolling. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_MOVE, si0.bounds_dip.x + 20.0f, si0.bounds_dip.y + 40.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    si_after = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si_after));
    y_after = si_after.bounds_dip.y;
    LNV_CHECK(y_after < y_before - 40.0f);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, si0.bounds_dip.x + 20.0f, si0.bounds_dip.y + 40.0f,
             LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 52 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 56 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(log.exec_count, 0u);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

/* Results of a provider that come in while a finger holds the list must not move it. */
static void test_ki330_results_during_touch_scroll(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvPaletteProviderDesc pd = lnv_palette_provider_desc_default();
    LnvPaletteProviderId pid = 0u;
    Wb4ProvCtx_ pc;
    LnvPaletteItem items[40];
    LnvSemanticInfo si;
    float x, y, to, first_at, held_at;
    bool accepted = false;
    uint32_t i;

    memset(&pc, 0, sizeof(pc));
    memset(items, 0, sizeof(items));
    for (i = 0u; i < 40u; ++i) {
        items[i].item_id = i + 1u;
        items[i].label_utf8 = "symbol";
        items[i].enabled = true;
    }
    LNV_REQUIRE(wb4_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    pd.prefix_utf8 = "@";
    pd.query = wb4_prov_query_;
    pd.execute = wb4_prov_exec_;
    pd.user = &pc;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pd, &pid));
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@s"));
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, pc.held, items, 40u, false, &accepted));
    LNV_CHECK(accepted);
    wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    x = si.bounds_dip.x + 20.0f;
    first_at = si.bounds_dip.y;
    y = first_at + si.bounds_dip.h * 2.5f;
    to = first_at;
    /* The row under the finger is the selected one; it is half out of the list afterwards. */
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, x, y, LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 28 * LNV_NS_PER_MS);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_MOVE, x, to, LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 32 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 36 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    held_at = si.bounds_dip.y;
    LNV_CHECK_NEAR(held_at, first_at - (y - to), 0.01f);
    LNV_CHECK_OK(lnv_command_palette_submit_results(e.ui, pal, pc.held, items, 40u, true, &accepted));
    LNV_CHECK(accepted);
    wb4_pump_(e.ui, 40 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si));
    LNV_CHECK_NEAR(si.bounds_dip.y, held_at, 0.01f);
    wb4_ptr_(e.ui, LNV_EVENT_POINTER_UP, x, to, LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 7u, 44 * LNV_NS_PER_MS);
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(pc.exec_calls, 0u);

    if (pc.held != NULL) lnv_palette_query_release(pc.held);
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

/* Case 4: wheel-scrolled away from selected row -> refresh must NOT jump back to selected row. */
static void test_ki330_wheel_scrolled_away_stays_on_refresh(void)
{
    Wb4Env_ e;
    LnvNode pal = {0u};
    LnvCommand cmds[60];
    Ki330ExecLog_ log;
    LnvSemanticInfo si0;
    LnvEvent wev;
    float y_scrolled, y_after;
    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(wb4_env_init_(&e));
    ki330_make_cmds_(e.ui, cmds, 60u, &log);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, ""));
    wb4_pump_(e.ui, 24 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    /* Row 0 is selected. Wheel down far enough that row 0 is well off the top of the list. */
    memset(&wev, 0, sizeof(wev));
    wev.type = LNV_EVENT_POINTER_WHEEL;
    wev.timestamp_ns = 28 * LNV_NS_PER_MS;
    wev.u.pointer.x = si0.bounds_dip.x + 20.0f;
    wev.u.pointer.y = si0.bounds_dip.y + 40.0f;
    wev.u.pointer.wheel_y = -10.0f;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &wev));
    wb4_pump_(e.ui, 36 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    y_scrolled = si0.bounds_dip.y;
    LNV_CHECK(y_scrolled < 0.0f);
    /* Refresh commands while row 0 is off-screen -> scroll position MUST NOT jump back to row 0. */
    lnv_ui_command_set_enabled(e.ui, cmds[59], false);
    wb4_pump_(e.ui, 44 * LNV_NS_PER_MS);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(pal, 1u), &si0));
    y_after = si0.bounds_dip.y;
    LNV_CHECK(fabsf(y_after - y_scrolled) < 1.0f);

    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

static void wb4_ki353_pending_prov_(LnvPaletteQuery *query, void *user)
{
    LNV_UNUSED(query);
    LNV_UNUSED(user);
}

static void wb4_ki353_noop_exec_(void *user, uint64_t item_id)
{
    LNV_UNUSED(user);
    LNV_UNUSED(item_id);
}

/* KI-353: ToolBar & CommandPalette built-in strings can be translated via lnv_ui_set_string_overrides. */
static void test_ki353_string_overrides(void)
{
    Wb4Env_ e;
    LnvNode tb = {0u}, pal = {0u}, tf_child = {0u};
    LnvCommand c1 = {0u}, c2 = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[4];
    LnvPaletteProviderDesc pdesc;
    LnvUiStringEntry ov[5];
    Wb4ExecCtx_ ec;
    Wb4SemRec_ srec;
    LnvSemanticInfo si;
    const char *ph;
    uint32_t i;

    LNV_CHECK(wb4_env_init_(&e));
    memset(&ec, 0, sizeof(ec));
    memset(&srec, 0, sizeof(srec));
    lnv_ui_set_semantic_observer(e.ui, wb4_sem_obs_, &srec);

    ov[0].id = LNV_UI_STR_TOOLBAR_MORE;   ov[0].utf8 = "Mehr Elemente";
    ov[1].id = LNV_UI_STR_PALETTE_PROMPT; ov[1].utf8 = "Befehl eingeben...";
    ov[2].id = LNV_UI_STR_PALETTE_EMPTY;  ov[2].utf8 = "Keine Treffer";
    ov[3].id = LNV_UI_STR_PALETTE_COUNT;  ov[3].utf8 = "{0} Treffer";
    ov[4].id = LNV_UI_STR_PALETTE_SEARCH; ov[4].utf8 = "Suche...";
    LNV_CHECK_OK(lnv_ui_set_string_overrides(e.ui, ov, 5u));

    cd = lnv_command_desc_default();
    cd.execute = wb4_exec_global_;
    cd.user = &ec;
    cd.name = "t.alpha"; cd.label = "Alpha Action Long Label";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    cd.name = "t.beta";  cd.label = "Beta Action Long Label";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));

    /* 1. ToolBar overflow button accessible name uses LNV_UI_STR_TOOLBAR_MORE. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_set_length(e.ui, tb, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, (uint32_t)LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    memset(tbi, 0, sizeof(tbi));
    for (i = 0u; i < 4u; ++i) {
        tbi[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
        tbi[i].command_name = (i % 2u == 0u) ? "t.alpha" : "t.beta";
    }
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 4u));
    wb4_pump_(e.ui, 16 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Mehr Elemente") == 0);

    /* 2. CommandPalette prompt placeholder, count announcement, empty announcement, and searching status. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal));
    pdesc = lnv_palette_provider_desc_default();
    pdesc.prefix_utf8 = "@";
    pdesc.query = wb4_ki353_pending_prov_;
    pdesc.execute = wb4_ki353_noop_exec_;
    LNV_CHECK_OK(lnv_command_palette_add_provider(e.ui, pal, &pdesc, NULL));

    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, NULL));
    wb4_pump_(e.ui, 32 * LNV_NS_PER_MS);
    tf_child = lnv_node_first_child(e.ui, pal);
    LNV_REQUIRE(tf_child.id != 0u);
    ph = lnv_node_get_string(e.ui, tf_child, LNV_PROP_PLACEHOLDER, NULL);
    LNV_CHECK(ph != NULL && strcmp(ph, "Befehl eingeben...") == 0);
    LNV_CHECK(strcmp(srec.last_live, "2 Treffer") == 0);

    /* Filter to 1 match -> "1 Treffer" */
    lnv_command_palette_close(e.ui, pal);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "Alpha"));
    wb4_pump_(e.ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(srec.last_live, "1 Treffer") == 0);

    /* Filter to 0 matches -> "Keine Treffer" */
    lnv_command_palette_close(e.ui, pal);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "zzzzzz"));
    wb4_pump_(e.ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(srec.last_live, "Keine Treffer") == 0);

    /* Trigger async provider -> Searching status in semantics value_text uses LNV_UI_STR_PALETTE_SEARCH */
    lnv_command_palette_close(e.ui, pal);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "@sym"));
    wb4_pump_(e.ui, 80 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(pal), &si));
    LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, "Suche...") == 0);

    /* Clear overrides -> defaults restore to English. */
    LNV_CHECK_OK(lnv_ui_set_string_overrides(e.ui, NULL, 0u));
    wb4_pump_(e.ui, 96 * LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "More toolbar items") == 0);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(pal), &si));
    LNV_CHECK(si.base.value_text != NULL && strcmp(si.base.value_text, "Searching\xE2\x80\xA6") == 0);

    lnv_command_palette_close(e.ui, pal);
    lnv_node_destroy(e.ui, pal);
    wb4_env_destroy_(&e);
}

LNV_TEST_SUITE(ui_workbench_p4) = {
    {"ui.workbench.cp_fuzzy_ranking", test_cp_fuzzy_ranking},
    {"ui.workbench.cp_focus_scope_keyboard_and_a11y", test_cp_focus_scope_keyboard_and_a11y},
    {"ui.workbench.cp_providers_and_async_tokens", test_cp_providers_and_async_tokens},
    {"ui.workbench.cp_scale_10k_perf", test_cp_scale_10k_perf},
    {"ui.workbench.cp_snapshots_and_pixels", test_cp_snapshots_and_pixels},
    {"ui.workbench.rv430_b1_4000_cmds_open_type_perf", test_rv430_b1_4000_cmds_open_type_perf},
    {"ui.workbench.rv430_nb9_builtin_query_oom", test_rv430_nb9_builtin_query_oom},
    {"ui.workbench.rv430_b2_rtl_labels_visible", test_rv430_b2_rtl_labels_visible},
    {"ui.workbench.rv430_b3_initial_query_caret_at_end", test_rv430_b3_initial_query_caret_at_end},
    {"ui.workbench.rv430_b4_fixed_top_edge", test_rv430_b4_fixed_top_edge},
    {"ui.workbench.rv430_b5_pointer_left_release_and_touch_drag", test_rv430_b5_pointer_left_release_and_touch_drag},
    {"ui.workbench.rv430_b6_blank_click_and_tab_keep_input_focus", test_rv430_b6_blank_click_and_tab_keep_input_focus},
    {"ui.workbench.rv430_b7_open_close_destroy_reentrancy", test_rv430_b7_open_close_destroy_reentrancy},
    {"ui.workbench.rv430_b8_query_callback_self_mutation", test_rv430_b8_query_callback_self_mutation},
    {"ui.workbench.rv430_nb7_popup_closed_visible", test_rv430_nb7_popup_closed_visible},
    {"ui.workbench.rv430_nb8_repeat_return_ignored", test_rv430_nb8_repeat_return_ignored},
    {"ui.workbench.rv430_nb11_remove_provider_marks_dirty", test_rv430_nb11_remove_provider_marks_dirty},
    {"ui.workbench.rv430_b9_codepoint_and_contiguous_match", test_rv430_b9_codepoint_and_contiguous_match},
    {"ui.workbench.rv430_nb2_mnemonic_stripped_and_nb12_span_boundary", test_rv430_nb2_mnemonic_stripped_and_nb12_span_boundary},
    {"ui.workbench.rv430_nb12_reject_mid_codepoint_span", test_rv430_nb12_reject_mid_codepoint_span},
    {"ui.workbench.rv430_b10_virtual_children_and_focus", test_rv430_b10_virtual_children_and_focus},
    {"ui.workbench.rv430_b11_async_selection_score_searching_utf8_trunc", test_rv430_b11_async_selection_score_searching_utf8_trunc},
    {"ui.workbench.rv430_nb4_command_change_refreshes_open_palette", test_rv430_nb4_command_change_refreshes_open_palette},
    {"ui.workbench.rv430_nb5_open_from_toolbar_inherits_editor_scope", test_rv430_nb5_open_from_toolbar_inherits_editor_scope},
    {"ui.workbench.rv430_nb6_empty_prefix_merges_with_builtins", test_rv430_nb6_empty_prefix_merges_with_builtins},
    {"ui.workbench.rv430_b12_interactions_and_edge_cases", test_rv430_b12_interactions_and_edge_cases},
    {"ui.workbench.rv430_b12_visual_elements", test_rv430_b12_visual_elements},
    {"ui.workbench.rv430b_typing_resets_selection_to_top", test_rv430b_typing_resets_selection_to_top},
    {"ui.workbench.rv430b_cmd_refresh_preserves_scroll_and_coalesces", test_rv430b_cmd_refresh_preserves_scroll_and_coalesces},
    {"ui.workbench.rv430b_mixed_provider_reserve_and_open_reentry", test_rv430b_mixed_provider_reserve_and_open_reentry},
    {"ui.workbench.rv430b_missed_mutations", test_rv430b_missed_mutations},
    {"ui.workbench.mixed_refresh_oom", test_mixed_refresh_oom},
    {"ui.workbench.ki330_press_release_with_refresh", test_ki330_press_release_with_refresh},
    {"ui.workbench.ki330_same_frame_click_and_refresh", test_ki330_same_frame_click_and_refresh},
    {"ui.workbench.ki330_touch_scroll_survives_refresh", test_ki330_touch_scroll_survives_refresh},
    {"ui.workbench.ki330_results_during_touch_scroll", test_ki330_results_during_touch_scroll},
    {"ui.workbench.ki330_wheel_scrolled_away_stays_on_refresh", test_ki330_wheel_scrolled_away_stays_on_refresh},
    {"ui.workbench.ki353_string_overrides", test_ki353_string_overrides},
};
LNV_TEST_SUITE_COUNT(ui_workbench_p4);
