/*
 * libFuzzer target for LnvKeymap versioned JSON deserialization, atomic rollback,
 * and save/load round-trip idempotence (RFC-0028 §4.2, T5-WB-01).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui_workbench.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fuzz_km_log_noop_(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    LNV_UNUSED(record);
}

static void fuzz_km_exec_noop_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvContextDesc cd;
    LnvLogSink sink;
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContext *ctx = NULL;
    LnvUiDesc ud;
    LnvUi *ui = NULL;
    LnvCommandDesc cmd_d;
    LnvCommand cmd = {0u};
    LnvKeyChord sentinel;
    LnvKeyChord eff[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
    uint32_t eff_cnt = 0u;
    LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
    LnvResult r;

    if (size > LNV_KEYMAP_MAX_JSON_BYTES + 128u) return 0;

    sink = lnv_log_sink_init();
    sink.write = fuzz_km_log_noop_;
    sink.min_level = LNV_LOG_FATAL + 1u;
    lnv_tracking_allocator_init(&tr, NULL);
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    cd.log = &sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&tr);
        return 0;
    }
    ud = lnv_ui_desc_default();
    if (lnv_ui_create(ctx, &ud, &ui) != LNV_OK) {
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return 0;
    }

    cmd_d = lnv_command_desc_default();
    cmd_d.name = "file.save";
    cmd_d.label = "Save";
    cmd_d.shortcut.key = (LnvKey)'s';
    cmd_d.shortcut.mods = LNV_MOD_PRIMARY;
    cmd_d.execute = fuzz_km_exec_noop_;
    if (lnv_ui_command_create(ui, &cmd_d, &cmd) != LNV_OK) abort();

    memset(&sentinel, 0, sizeof(sentinel));
    sentinel.first.key = (LnvKey)'k';
    sentinel.first.mods = LNV_MOD_CTRL;
    sentinel.second.key = (LnvKey)'s';
    sentinel.second.mods = LNV_MOD_CTRL;
    if (lnv_ui_keymap_set_user(ui, "sentinel.cmd", &sentinel, 1u) != LNV_OK) abort();

    r = lnv_ui_keymap_load_json(ui, (const char *)data, size);
    if (r == LNV_OK) {
        LnvStrBuf saved1, saved2;
        LnvNode none = {0u};
        lnv_strbuf_init(&saved1, lnv_context_allocator(ctx));
        lnv_strbuf_init(&saved2, lnv_context_allocator(ctx));
        if (lnv_ui_keymap_save_json(ui, &saved1) == LNV_OK) {
            if (lnv_ui_keymap_load_json(ui, saved1.data, saved1.len) != LNV_OK) abort();
            if (lnv_ui_keymap_save_json(ui, &saved2) != LNV_OK) abort();
            if (saved1.len != saved2.len ||
                (saved1.len > 0u && memcmp(saved1.data, saved2.data, saved1.len) != 0)) {
                abort();
            }
        }
        lnv_strbuf_destroy(&saved2);
        lnv_strbuf_destroy(&saved1);
        (void)none;
    } else {
        /* Failure must leave prior user bindings 100% untouched. */
        LnvNode none = {0u};
        if (lnv_ui_keymap_get_effective(ui, "sentinel.cmd", none, eff,
                                        LNV_KEYMAP_MAX_CHORDS_PER_COMMAND, &eff_cnt, &orig) != LNV_OK ||
            orig != LNV_KEYBINDING_USER_OVERRIDE || eff_cnt != 1u ||
            eff[0].first.key != sentinel.first.key || eff[0].second.key != sentinel.second.key) {
            abort();
        }
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    if (st.live_count != 0u || st.live_bytes != 0u) abort();
    lnv_tracking_allocator_destroy(&tr);
    return 0;
}
