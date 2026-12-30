/*
 * What a screen reader costs on iOS, macOS and Android (RFC-0059 §4): src/app/a11y_tree.c over a page of a UI, without any system.
 * Per page: all of it read once; an update in which nothing changes, with the reader and without; one in which a clock goes on that the
 * reader is not on; and one that adds something, so that the stops are looked for again. SPDX-License-Identifier: MIT
 */
#include "../../src/app/a11y_tree.h"
#include "lunivect/core.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUNDS_MAX 10000u

typedef struct Page {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode column, clock, extra;
    LnvA11yTree_ tree;
    LnvStrBuf text;
    uint32_t tick;
} Page;

static double g_us[ROUNDS_MAX];

static int by_size(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static LnvNode add(Page *p, LnvWidgetClassId id, LnvNode parent, const char *text)
{
    LnvNode n = {0u};
    if (lnv_node_create(p->ui, id, &n) != LNV_OK) return n;
    if (text != NULL) (void)lnv_node_set_string(p->ui, n, LNV_PROP_TEXT, text);
    (void)lnv_node_append(p->ui, parent, n);
    return n;
}

static bool update(Page *p)
{
    LnvUiFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.time_ns = (int64_t)++p->tick * (LNV_NS_PER_SEC / 60);
    fi.width = 1280.0f;
    fi.height = 720.0f;
    fi.content_scale = 1.0f;
    return lnv_ui_begin_frame(p->ui, &fi) == LNV_OK && lnv_ui_update(p->ui) == LNV_OK;
}

static bool page_open(Page *p, uint32_t nodes)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    uint32_t i;
    memset(p, 0, sizeof(*p));
    if (lnv_context_create(&cd, &p->ctx) != LNV_OK || lnv_ui_create(p->ctx, &ud, &p->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(p->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) return false;
    p->column = add(p, LNV_WIDGET_COLUMN, lnv_ui_root(p->ui), NULL);
    p->clock = add(p, LNV_WIDGET_TEXT, p->column, "0:00");
    for (i = 0u; i < nodes / 5u; ++i) {
        const LnvNode row = add(p, LNV_WIDGET_ROW, p->column, NULL);
        LnvNode b;
        add(p, LNV_WIDGET_TEXT, row, "A setting");
        b = add(p, LNV_WIDGET_BUTTON, row, NULL);
        add(p, LNV_WIDGET_TEXT, b, "Change");
        add(p, LNV_WIDGET_BUTTON, row, "Reset");
    }
    lnv_strbuf_init(&p->text, lnv_default_allocator());
    return update(p) && update(p);
}

static void page_close(Page *p)
{
    lnv_strbuf_destroy(&p->text);
    if (p->ui != NULL) lnv_ui_destroy(p->ui);
    if (p->ctx != NULL) lnv_context_destroy(p->ctx);
}

static void report(const char *what, uint32_t nodes, uint32_t rounds)
{
    qsort(g_us, rounds, sizeof(double), by_size);
    printf("bench_ui_reader: nodes=%u %s p50=%.2f us p95=%.2f us max=%.2f us\n", (unsigned)nodes, what, g_us[rounds / 2u],
           g_us[(rounds - 1u) * 95u / 100u], g_us[rounds - 1u]);
}

/* One of the updates that an application has all the time; what is measured is all of it, or only what the reader does after it. */
static bool updates(Page *p, uint32_t nodes, uint32_t rounds, const char *what, int kind, bool reader)
{
    uint32_t i;
    for (i = 0u; i < rounds + 3u; ++i) {
        LnvA11yNews_ news;
        int64_t t0;
        if (kind == 1) {
            char text[32];
            (void)snprintf(text, sizeof(text), "%u:%02u", (unsigned)(p->tick / 60u), (unsigned)(p->tick % 60u));
            if (lnv_node_set_string(p->ui, p->clock, LNV_PROP_TEXT, text) != LNV_OK) return false;
        } else if (kind == 2) {
            if (p->extra.id != 0u) {
                lnv_node_destroy(p->ui, p->extra);
                p->extra.id = 0u;
            } else {
                p->extra = add(p, LNV_WIDGET_BUTTON, p->column, "New");
            }
        }
        if (kind != 0 && !update(p)) return false;
        t0 = lnv_time_now_ns();
        if (kind == 0 && !update(p)) return false;
        if (reader) (void)lnv_a11y_news_(&p->tree, (int64_t)p->tick * (LNV_NS_PER_SEC / 60), &news);
        if (i >= 3u) g_us[i - 3u] = (double)(lnv_time_now_ns() - t0) / 1000.0;
    }
    report(what, nodes, rounds);
    return true;
}

static bool run(uint32_t nodes, uint32_t rounds)
{
    Page p;
    bool ok = page_open(&p, nodes);
    ok = ok && updates(&p, nodes, rounds, "still, nobody listens", 0, false);
    if (ok) {
        uint32_t i, k, n = 0u;
        lnv_a11y_tree_init_(&p.tree, p.ui, lnv_default_allocator(), NULL, NULL);
        ok = lnv_ui_set_semantic_observer(p.ui, lnv_a11y_observe_, &p.tree) == LNV_OK;
        for (i = 0u; i < rounds && ok; ++i) {
            const int64_t t0 = lnv_time_now_ns();
            const LnvA11yStop_ *s;
            p.tree.stale = true;
            p.tree.screen_count = 0u;
            s = lnv_a11y_stops_(&p.tree, &n);
            for (k = 0u; k < n && ok; ++k) {
                LnvA11yNode_ node;
                lnv_strbuf_clear(&p.text);
                ok = lnv_a11y_read_(p.ui, s[k].id, &p.text, &node) == LNV_OK;
            }
            g_us[i] = (double)(lnv_time_now_ns() - t0) / 1000.0;
        }
        ok = ok && n == 1u + nodes / 5u * 3u;
        if (ok) {
            report("all of it read", nodes, rounds);
            lnv_a11y_reached_(&p.tree, lnv_a11y_stops_(&p.tree, &n)[1].number);
        }
        ok = ok && updates(&p, nodes, rounds, "still, with a reader", 0, true) && updates(&p, nodes, rounds, "a clock goes on", 1, true) &&
             updates(&p, nodes, rounds, "something comes or goes", 2, true);
        (void)lnv_ui_set_semantic_observer(p.ui, NULL, NULL);
        lnv_a11y_tree_destroy_(&p.tree);
    }
    page_close(&p);
    return ok;
}

int main(int argc, char **argv)
{
    uint32_t rounds = 500u;
    int i;
    for (i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--rounds") == 0) {
            const long v = strtol(argv[++i], NULL, 10);
            if (v > 0 && v <= (long)ROUNDS_MAX) rounds = (uint32_t)v;
        }
    }
    return run(200u, rounds) && run(2000u, rounds) ? 0 : 1;
}
