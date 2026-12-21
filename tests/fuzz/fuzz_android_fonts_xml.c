/*
 * Fuzz target: bounded Android /system/etc/fonts.xml parser & matcher (T7-AND-01 Part 4, RFC-0025).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - always terminates on arbitrary byte input (including NULs, bad entities, deep nesting, huge input);
 *   - zero leaked allocations on both success and error paths;
 *   - on LNV_OK, every parsed font filename passes lnv_and_fonts_is_safe_filename_ and weight is 1..1000;
 *   - family matching and fallback collection handle aliases/cycles without crashing or leaking.
 */
#if !defined(__ANDROID__)
#  define LNV_TEXT_ANDROID_HELPERS_TEST 1
#endif
#include "text_internal.h"
#if !defined(__ANDROID__)
#  include "platform_android.c"
#endif

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvAndFontsTable_ tbl;
    LnvResult r;
    uint32_t i;
    char fam[64];
    const LnvAndFontEntry_ *cands[16];

    /* Cap extremely large fuzz buffers only above parser's own limit + margin so oversize rejection runs. */
    size_t use_sz = size;
    if (use_sz > (size_t)LNV_AND_FONTS_XML_MAX_BYTES + 64u) {
        use_sz = (size_t)LNV_AND_FONTS_XML_MAX_BYTES + 64u;
    }

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    memset(&tbl, 0, sizeof(tbl));

    r = lnv_and_fonts_xml_parse_(&tracker.iface, (const char *)data, use_sz, &tbl);
    if (r == LNV_OK) {
        if (tbl.family_count > LNV_AND_FONTS_MAX_FAMILIES) abort();
        if (tbl.font_count > LNV_AND_FONTS_MAX_FONTS) abort();
        if (tbl.alias_count > LNV_AND_FONTS_MAX_ALIASES) abort();
        for (i = 0u; i < tbl.font_count; ++i) {
            const LnvAndFontEntry_ *e = &tbl.fonts[i];
            if (!lnv_and_fonts_is_safe_filename_(e->filename)) abort();
            if (e->weight < 1u || e->weight > 1000u) abort();
        }
        (void)lnv_and_fonts_table_match_family_(&tbl, "system-ui", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
        (void)lnv_and_fonts_table_match_family_(&tbl, "serif", 700u, LNV_FONT_STYLE_ITALIC, "ja", fam, sizeof(fam));
        (void)lnv_and_fonts_table_match_family_(&tbl, "monospace", 400u, LNV_FONT_STYLE_NORMAL, NULL, fam, sizeof(fam));
        (void)lnv_and_fonts_table_match_family_(&tbl, "arial", 500u, LNV_FONT_STYLE_NORMAL, "zh-Hans", fam, sizeof(fam));
        (void)lnv_and_fonts_table_match_family_(&tbl, "loop-a", 400u, LNV_FONT_STYLE_NORMAL, NULL, fam, sizeof(fam));
        (void)lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "zh-Hans",
                                                     "sans-serif", false, cands, 16u);
        (void)lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "th",
                                                     "serif", true, cands, 16u);
        lnv_and_fonts_table_destroy_(&tbl);
    }

    lnv_tracking_allocator_stats(&tracker, &st);
    lnv_tracking_allocator_destroy(&tracker);
    if (st.live_count != 0u) abort();
    return 0;
}
