/*
 * libFuzzer target: fuzz_layout_binary (T3-LAY-03, RFC-0015 §4, §9).
 *
 * Feeds arbitrary untrusted byte streams to `lnv_layout_load_binary`, and when a document passes
 * strict validation, exercises `lnv_layout_doc_create_theme`, headless `lnv_layout_instantiate`,
 * `lnv_ui_update`, `lnv_layout_apply_patch`, and teardown to verify zero crashes, zero OOB, and
 * bounded memory / zero leaks.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/layout.h"
#include "lunivect/ui_machine.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static LnvContext *g_ctx = NULL;
static LnvUi      *g_ui  = NULL;
static LnvStore   *g_st  = NULL;

static uint32_t fuzz_crc32c_(const uint8_t *buf, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    for (i = 0u; i < len; ++i) {
        int b;
        crc ^= (uint32_t)buf[i];
        for (b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0x82F63B78u & mask);
        }
    }
    return ~crc;
}

static void fuzz_put_u32le_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void ensure_init_(void)
{
    LnvContextDesc cd;
    LnvValue v;
    if (g_ctx != NULL) return;
    cd = lnv_context_desc_default();
    if (lnv_context_create(&cd, &g_ctx) != LNV_OK) return;
    if (lnv_ui_create(g_ctx, NULL, &g_ui) != LNV_OK) return;
    (void)lnv_ui_register_builtin_widgets(g_ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
    (void)lnv_layout_enable_machines(g_ui);
    if (lnv_store_create(g_ctx, NULL, &g_st) != LNV_OK) return;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 2;
    (void)lnv_store_set(g_st, "count", &v);
    (void)lnv_store_set(g_st, "items.count", &v);
    (void)lnv_store_set(g_st, "sel", &v);
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "fuzz";
    v.u.str.len = 4u;
    (void)lnv_store_set(g_st, "title", &v);
    (void)lnv_store_set(g_st, "items[0].name", &v);
    (void)lnv_store_set(g_st, "items[1].name", &v);
    (void)lnv_store_set(g_st, "m.word", &v);
    v = lnv_value_float(12.0f);
    (void)lnv_store_set(g_st, "m.w", &v);
    v = lnv_value_color(lnv_color8(10u, 20u, 30u, 255u));
    (void)lnv_store_set(g_st, "m.color", &v);
    v = lnv_value_int(7);
    (void)lnv_store_set(g_st, "m.n", &v);
}

static void frame_(int64_t ms)
{
    static int64_t now_ns = 0;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    now_ns += ms * LNV_NS_PER_MS;
    fi.width = 640.0f;
    fi.height = 480.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = now_ns;
    (void)lnv_ui_begin_frame(g_ui, &fi);
    (void)lnv_ui_update(g_ui);
}

/* State machines go from state to state (RFC-0058): what their conditions in the corpus read. */
static void pull_(LnvNode root, bool held, float distance)
{
    const LnvValue h = lnv_value_bool(held), d = lnv_value_float(distance);
    (void)lnv_store_set(g_st, "pull.held", &h);
    (void)lnv_store_set(g_st, "pull.distance", &d);
    frame_(16);
    (void)lnv_node_machine_fire(g_ui, root, "refreshed");
    frame_(16);
}

/* What a machine shows has the type that the property has, whatever the file has said of it. */
static void types_(LnvNode n, uint32_t *budget)
{
    LnvNode c;
    LnvPropId id;
    if (*budget == 0u) return;
    --*budget;
    for (id = 1u; id < 256u; ++id) {
        LnvPropertyInfo info;
        LnvValue v;
        if (lnv_node_value_source(g_ui, n, id) != LNV_SOURCE_MACHINE) continue;
        if (lnv_ui_property_info(g_ui, id, &info) != LNV_OK || lnv_node_get(g_ui, n, id, &v) != LNV_OK) abort();
        if (v.type != info.type && !(v.type == LNV_VALUE_COLOR_WIDE && info.type == LNV_VALUE_COLOR)) abort();
        if (v.type == LNV_VALUE_ENUM && v.u.bits >= info.value_name_count) abort();
    }
    for (c = lnv_node_first_child(g_ui, n); c.id != 0u; c = lnv_node_next_sibling(g_ui, c)) types_(c, budget);
}

/* The nodes that a machine speaks of come after the machine, and go, and come again (`when` of the files in the corpus). */
static void late_(LnvNode root)
{
    int i;
    for (i = 0; i < 4; ++i) {
        const LnvValue there = lnv_value_bool(i % 2 == 0), on = lnv_value_bool(i >= 2);
        uint32_t budget = 32u;
        (void)lnv_store_set(g_st, "m.late", &there);
        (void)lnv_store_set(g_st, "m.on", &on);
        frame_(16);
        types_(root, &budget);
    }
}

static void fuzz_exercise_bytes_(const uint8_t *buf, size_t len)
{
    LnvLayoutLoadDesc ld;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvResult r;

    ld = lnv_layout_load_desc_default();
    ld.source_name = "<fuzz.lnvlb>";
    r = lnv_layout_load_binary(g_ctx, buf, len, &ld, &doc, &diags);
    lnv_layout_diag_list_destroy(diags);

    if (r == LNV_OK && doc != NULL) {
        LnvLayoutDocKind k = lnv_layout_doc_kind(doc);
        if (k == LNV_LAYOUT_DOC_THEME || k == LNV_LAYOUT_DOC_STYLE_SHEET) {
            LnvTheme *th = NULL;
            if (lnv_layout_doc_create_theme(doc, NULL, &th) == LNV_OK && th != NULL) {
                lnv_theme_release(th);
            }
        } else if (k == LNV_LAYOUT_DOC_UI) {
            LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
            LnvLayoutInstance *inst = NULL;
            idesc.model = lnv_store_model(g_st);
            if (lnv_layout_instantiate(g_ui, doc, &idesc, &inst) == LNV_OK && inst != NULL) {
                const LnvNode root = lnv_layout_instance_root(inst);
                frame_(16);
                if (lnv_node_machine_state(g_ui, root) != NULL) {
                    pull_(root, true, 80.0f);
                    pull_(root, false, 0.0f);
                    frame_(700);
                    late_(root);
                }
                (void)lnv_layout_apply_patch(inst, doc, NULL);
                lnv_layout_instance_destroy(inst);
            }
        }
        lnv_layout_doc_release(doc);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 131072u) return 0; /* keep fuzz iteration fast while exercising full limits */
    ensure_init_();
    if (g_ctx == NULL || g_ui == NULL || g_st == NULL) return 0;

    /* 1. Exercise raw untrusted bytes directly (checks magic/size/CRC rejection paths). */
    fuzz_exercise_bytes_(data, size);

    /* 2. Fix total_size [12..16) and CRC32C [24..28) on a copy so mutations penetrate past
     *    the header into section decoders, instantiation, bindings, themes, and hot reload. */
    if (size >= 64u) {
        uint8_t *copy = (uint8_t *)malloc(size);
        if (copy != NULL) {
            uint32_t crc;
            memcpy(copy, data, size);
            fuzz_put_u32le_(copy + 12u, (uint32_t)size);
            memset(copy + 24u, 0, 4u);
            crc = fuzz_crc32c_(copy, size);
            fuzz_put_u32le_(copy + 24u, crc);
            fuzz_exercise_bytes_(copy, size);
            free(copy);
        }
    }
    return 0;
}
