/*
 * libFuzzer target for TextArea editing state machine (T5-UI-05, RFC-0023 §6.1).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui_pro.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern LnvResult lnv_text_area_set_undo_budget_for_test_(LnvUi *ui, LnvNode node, size_t max_bytes);
extern LnvResult lnv_text_area_verify_for_test_(const LnvUi *ui, LnvNode node);

static LnvContext *g_fuzz_ta_ctx = NULL;
static LnvUi *g_fuzz_ta_ui = NULL;
static LnvNode g_fuzz_ta_node = {0};

static bool fuzz_ta_init_(void)
{
    LnvContextDesc cdesc = lnv_context_desc_default();
    LnvUiDesc udesc = lnv_ui_desc_default();
    LnvNode root = {0};
    if (g_fuzz_ta_ui != NULL) return true;
    if (lnv_context_create(&cdesc, &g_fuzz_ta_ctx) != LNV_OK) return false;
    if (lnv_ui_create(g_fuzz_ta_ctx, &udesc, &g_fuzz_ta_ui) != LNV_OK) {
        lnv_context_destroy(g_fuzz_ta_ctx);
        g_fuzz_ta_ctx = NULL;
        return false;
    }
    if (lnv_ui_register_builtin_widgets(g_fuzz_ta_ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_PRO) != LNV_OK) {
        lnv_ui_destroy(g_fuzz_ta_ui);
        lnv_context_destroy(g_fuzz_ta_ctx);
        g_fuzz_ta_ui = NULL;
        g_fuzz_ta_ctx = NULL;
        return false;
    }
    root = lnv_ui_root(g_fuzz_ta_ui);
    if (root.id == 0u ||
        lnv_node_create(g_fuzz_ta_ui, LNV_WIDGET_TEXT_AREA, &g_fuzz_ta_node) != LNV_OK ||
        lnv_node_append(g_fuzz_ta_ui, root, g_fuzz_ta_node) != LNV_OK) {
        lnv_ui_destroy(g_fuzz_ta_ui);
        lnv_context_destroy(g_fuzz_ta_ctx);
        g_fuzz_ta_ui = NULL;
        g_fuzz_ta_ctx = NULL;
        return false;
    }
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t pos = 0u;
    uint32_t steps = 0u;
    if (data == NULL || size == 0u || size > 65536u) return 0;
    if (!fuzz_ta_init_()) return 0;

    (void)lnv_node_set_int(g_fuzz_ta_ui, g_fuzz_ta_node, LNV_PROP_MAX_LENGTH, 0);
    (void)lnv_text_area_set_undo_budget_for_test_(g_fuzz_ta_ui, g_fuzz_ta_node, 0u);
    (void)lnv_text_area_set_text(g_fuzz_ta_ui, g_fuzz_ta_node, "", 0u);

    /* Dedicated regression trigger for LNV_TEXT_AREA_MAX_LINES + 1 wraparound (§0). */
    if (size >= 4u && data[0] == 'N' && data[1] == 'L' && data[2] == '0' && data[3] == '1') {
        size_t big_len = (size_t)LNV_TEXT_AREA_MAX_LINES + 1u;
        char *big = (char *)malloc(big_len);
        if (big != NULL) {
            LnvTextRange rng = {1u, 1u};
            memset(big, '\n', big_len);
            if (lnv_text_area_set_text(g_fuzz_ta_ui, g_fuzz_ta_node, big, big_len) != LNV_ERR_LIMIT_EXCEEDED) {
                free(big);
                abort();
            }
            if (lnv_text_area_verify_for_test_(g_fuzz_ta_ui, g_fuzz_ta_node) != LNV_OK) {
                free(big);
                abort();
            }
            (void)lnv_text_area_set_text(g_fuzz_ta_ui, g_fuzz_ta_node, "ab", 2u);
            if (lnv_text_area_replace_range(g_fuzz_ta_ui, g_fuzz_ta_node, rng, big, big_len) !=
                LNV_ERR_LIMIT_EXCEEDED) {
                free(big);
                abort();
            }
            free(big);
            if (lnv_text_area_verify_for_test_(g_fuzz_ta_ui, g_fuzz_ta_node) != LNV_OK) abort();
        }
        return 0;
    }

    while (pos < size && steps < 256u) {
        uint8_t op = data[pos++];
        size_t len = 0u;
        LnvTextRange rng = {0u, 0u};
        ++steps;
        (void)lnv_text_area_byte_length(g_fuzz_ta_ui, g_fuzz_ta_node, &len);
        switch (op & 7u) {
        case 0u: { /* set_text */
            uint8_t n = pos < size ? data[pos++] : 0u;
            size_t avail = size - pos;
            size_t take = n < avail ? (size_t)n : avail;
            (void)lnv_text_area_set_text(g_fuzz_ta_ui, g_fuzz_ta_node,
                                         (const char *)(data + pos), take);
            pos += take;
            break;
        }
        case 1u: { /* replace_range */
            uint32_t a = pos < size ? (uint32_t)data[pos++] : 0u;
            uint32_t b = pos < size ? (uint32_t)data[pos++] : 0u;
            uint8_t n = pos < size ? data[pos++] : 0u;
            size_t avail = size - pos;
            size_t take = n < avail ? (size_t)n : avail;
            if (len > 0u) {
                a %= (uint32_t)(len + 1u);
                b %= (uint32_t)(len + 1u);
                if (a > b) { uint32_t t = a; a = b; b = t; }
            } else {
                a = 0u; b = 0u;
            }
            rng.start_byte = a;
            rng.end_byte = b;
            (void)lnv_text_area_replace_range(g_fuzz_ta_ui, g_fuzz_ta_node, rng,
                                              (const char *)(data + pos), take);
            pos += take;
            break;
        }
        case 2u: { /* set_selection */
            uint32_t a = pos < size ? (uint32_t)data[pos++] : 0u;
            uint32_t b = pos < size ? (uint32_t)data[pos++] : 0u;
            if (len > 0u) {
                a %= (uint32_t)(len + 1u);
                b %= (uint32_t)(len + 1u);
                if (a > b) { uint32_t t = a; a = b; b = t; }
            } else {
                a = 0u; b = 0u;
            }
            rng.start_byte = a;
            rng.end_byte = b;
            (void)lnv_text_area_set_selection(g_fuzz_ta_ui, g_fuzz_ta_node, rng);
            break;
        }
        case 3u:
            (void)lnv_text_area_undo(g_fuzz_ta_ui, g_fuzz_ta_node);
            break;
        case 4u:
            (void)lnv_text_area_redo(g_fuzz_ta_ui, g_fuzz_ta_node);
            break;
        case 5u: {
            uint32_t li = pos < size ? (uint32_t)data[pos++] : 0u;
            (void)lnv_text_area_scroll_to_line(g_fuzz_ta_ui, g_fuzz_ta_node, li);
            break;
        }
        case 6u: {
            uint8_t sub = (op >> 3u) & 3u;
            if (sub == 0u) {
                (void)lnv_node_set_bool(g_fuzz_ta_ui, g_fuzz_ta_node, LNV_PROP_WORD_WRAP, (op & 32u) != 0u);
            } else if (sub == 1u) {
                int32_t ts = (pos < size) ? (int32_t)(data[pos++] % 20u) : 4;
                (void)lnv_node_set_int(g_fuzz_ta_ui, g_fuzz_ta_node, LNV_PROP_TAB_SIZE, ts);
            } else if (sub == 2u) {
                (void)lnv_node_set_bool(g_fuzz_ta_ui, g_fuzz_ta_node, LNV_PROP_ACCEPT_TAB, (op & 32u) != 0u);
            } else {
                uint8_t n = pos < size ? data[pos++] : 0u;
                size_t avail = size - pos;
                size_t take = n < avail ? (size_t)n : avail;
                char sbuf[256];
                if (take > 255u) take = 255u;
                if (take > 0u) memcpy(sbuf, data + pos, take);
                sbuf[take] = '\0';
                (void)lnv_node_set_string(g_fuzz_ta_ui, g_fuzz_ta_node, LNV_PROP_TEXT, sbuf);
                pos += take;
            }
            break;
        }
        default: {
            if ((op & 8u) != 0u) {
                /* Small undo budget mode: exercise over-budget undo history clear + undo/redo. */
                size_t budget = (pos < size) ? (size_t)((data[pos++] & 0x3Fu) + 1u) : 16u;
                (void)lnv_text_area_set_undo_budget_for_test_(g_fuzz_ta_ui, g_fuzz_ta_node, budget);
            } else {
                uint32_t s = 0u, e = 0u;
                LnvSemanticId sid = lnv_semantic_id_node(g_fuzz_ta_node);
                uint32_t off = (len > 0u && pos < size) ? ((uint32_t)data[pos++] % (uint32_t)(len + 1u)) : 0u;
                (void)lnv_ui_semantic_text_unit_range(g_fuzz_ta_ui, sid, (op >> 3u) & 1u, off, &s, &e);
            }
            break;
        }
        }
        if (lnv_text_area_verify_for_test_(g_fuzz_ta_ui, g_fuzz_ta_node) != LNV_OK) abort();
    }
    return 0;
}
