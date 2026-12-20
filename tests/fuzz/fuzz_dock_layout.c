/*
 * libFuzzer target for DockSpace versioned UTF-8 JSON layout deserialization,
 * atomic rollback, and save/load round-trip idempotence (T5-UI-07 Step 2, RFC-0023 §2.7).
 * SPDX-License-Identifier: MIT
 *
 * Uses LnvTrackingAllocator per input to catch leaks and sized-free mismatches on rollback and
 * teardown. Prefix byte selects the host mode while preserving raw JSON corpus compatibility:
 *   - 0xF1 <ctl> <json>: reject create_floating_window after (ctl & 0x07u) successes
 *                        with LNV_ERR_UNSUPPORTED or LNV_ERR_OUT_OF_MEMORY (ctl & 0x08u).
 *   - 0xF2 <json>:       host without floating window support (create_floating_window == NULL).
 *   - otherwise:         normal floating host.
 */
#include "lunivect/ui_pro.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif
extern LnvResult lnv_dock_space_verify_for_test_(const LnvUi *ui, LnvNode dock);
#ifdef __cplusplus
}
#endif

typedef struct FuzzFloatHost_ {
    uint64_t next_id;
    uint64_t live_ids[LNV_UI_MAX_VIEWPORTS];
    uint32_t live_count;
    bool inject_fail;
    uint32_t fail_after;
    uint32_t create_calls;
    LnvResult fail_result;
} FuzzFloatHost_;

static LnvResult fuzz_ds_create_float_(void *user, const char *title_utf8, LnvRect placement_hint_dip,
                                       LnvViewportId viewport, uint64_t *out_host_win_id)
{
    FuzzFloatHost_ *h = (FuzzFloatHost_ *)user;
    LNV_UNUSED(title_utf8);
    LNV_UNUSED(placement_hint_dip);
    LNV_UNUSED(viewport);
    if (h->inject_fail && h->create_calls >= h->fail_after) {
        return h->fail_result;
    }
    if (h->live_count >= LNV_UI_MAX_VIEWPORTS) return LNV_ERR_LIMIT_EXCEEDED;
    h->create_calls++;
    h->next_id++;
    h->live_ids[h->live_count++] = h->next_id;
    *out_host_win_id = h->next_id;
    return LNV_OK;
}

static void fuzz_ds_destroy_float_(void *user, uint64_t host_win_id)
{
    FuzzFloatHost_ *h = (FuzzFloatHost_ *)user;
    uint32_t i;
    for (i = 0u; i < h->live_count; ++i) {
        if (h->live_ids[i] == host_win_id) {
            h->live_ids[i] = h->live_ids[h->live_count - 1u];
            h->live_count--;
            return;
        }
    }
    abort(); /* double-destroy or unknown host_win_id */
}

static uint32_t fuzz_ds_count_floating_(const LnvUi *ui, LnvNode dock)
{
    static const char *const k_panels[4] = {"editor", "outline", "console", "search"};
    uint32_t i, fl = 0u;
    for (i = 0u; i < 4u; ++i) {
        bool is_fl = false;
        if (lnv_dock_space_is_floating(ui, dock, k_panels[i], &is_fl) != LNV_OK) abort();
        if (is_fl) fl++;
    }
    return fl;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const k_panels[4] = {"editor", "outline", "console", "search"};
    LnvTrackingAllocator tracker;
    LnvContextDesc cdesc;
    LnvUiDesc udesc;
    LnvUiHostServices host;
    FuzzFloatHost_ fh;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root = {0u}, dock = {0u};
    LnvStrBuf before, after, after2;
    const uint8_t *payload = data;
    size_t payload_size = size;
    bool use_float_host = true;
    uint32_t i;
    LnvResult r;

    if (data == NULL || size > LNV_DOCK_MAX_JSON_BYTES + 64u) return 0;

    memset(&fh, 0, sizeof(fh));
    if (size >= 2u && data[0] == 0xF1u) {
        fh.inject_fail = true;
        fh.fail_after = (uint32_t)(data[1] & 0x07u);
        fh.fail_result = (data[1] & 0x08u) != 0u ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_UNSUPPORTED;
        payload = data + 2u;
        payload_size = size - 2u;
    } else if (size >= 1u && data[0] == 0xF2u) {
        use_float_host = false;
        payload = data + 1u;
        payload_size = size - 1u;
    }

    if (lnv_tracking_allocator_init(&tracker, lnv_default_allocator()) != LNV_OK) return 0;

    cdesc = lnv_context_desc_default();
    cdesc.allocator = &tracker.iface;
    if (lnv_context_create(&cdesc, &ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&tracker);
        return 0;
    }

    udesc = lnv_ui_desc_default();
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &fh;
    if (use_float_host) {
        host.create_floating_window = fuzz_ds_create_float_;
        host.destroy_floating_window = fuzz_ds_destroy_float_;
    }
    udesc.host = &host;

    if (lnv_ui_create(ctx, &udesc, &ui) != LNV_OK) abort();
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC | LNV_WIDGETS_LAYOUT | LNV_WIDGETS_PRO) != LNV_OK) {
        abort();
    }
    root = lnv_ui_root(ui);
    if (root.id == 0u ||
        lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) != LNV_OK ||
        lnv_node_append(ui, root, dock) != LNV_OK) {
        abort();
    }
    for (i = 0u; i < 4u; ++i) {
        LnvNode content = {0u};
        LnvDockPanelDesc d = lnv_dock_panel_desc_default();
        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &content) != LNV_OK) abort();
        d.panel_id = k_panels[i];
        d.content = content;
        if (lnv_dock_space_add_panel(ui, dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f) != LNV_OK) abort();
    }

    lnv_strbuf_init(&before, &tracker.iface);
    lnv_strbuf_init(&after, &tracker.iface);
    lnv_strbuf_init(&after2, &tracker.iface);

    if (lnv_dock_space_save_layout(ui, dock, &before) != LNV_OK) abort();

    {
        uint32_t pre_live = fh.live_count;
        r = lnv_dock_space_load_layout(ui, dock, (const char *)payload, payload_size);
        if (lnv_dock_space_verify_for_test_(ui, dock) != LNV_OK) abort();
        if (fh.live_count != fuzz_ds_count_floating_(ui, dock)) abort();
        if (!use_float_host && fh.live_count != 0u) abort();

        if (lnv_dock_space_save_layout(ui, dock, &after) != LNV_OK) abort();
        if (r != LNV_OK) {
            /* Atomic rollback invariant: failed load MUST NOT mutate workspace layout or floating windows. */
            if (fh.live_count != pre_live) abort();
            if (before.len != after.len ||
                (before.len > 0u && memcmp(lnv_strbuf_cstr(&before), lnv_strbuf_cstr(&after), before.len) != 0)) {
                abort();
            }
        } else {
            /* Idempotence invariant: saving a successfully loaded layout and reloading it must match. */
            if (lnv_dock_space_load_layout(ui, dock, lnv_strbuf_cstr(&after), after.len) != LNV_OK) abort();
            if (lnv_dock_space_verify_for_test_(ui, dock) != LNV_OK) abort();
            if (fh.live_count != fuzz_ds_count_floating_(ui, dock)) abort();
            if (lnv_dock_space_save_layout(ui, dock, &after2) != LNV_OK) abort();
            if (after.len != after2.len ||
                (after.len > 0u && memcmp(lnv_strbuf_cstr(&after), lnv_strbuf_cstr(&after2), after.len) != 0)) {
                abort();
            }
        }
    }

    lnv_strbuf_destroy(&after2);
    lnv_strbuf_destroy(&after);
    lnv_strbuf_destroy(&before);
    lnv_ui_destroy(ui);
    if (fh.live_count != 0u) abort();
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        if (st.live_count != 0u || st.live_bytes != 0u) abort();
    }
    lnv_tracking_allocator_destroy(&tracker);
    return 0;
}
