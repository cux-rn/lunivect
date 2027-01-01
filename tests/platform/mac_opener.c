/*
 * For the tests on a Mac: a program that files are opened with. It writes down what it has been asked for, and ends.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/files.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"
#include "lunivect/platform.h"

int main(void)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvStrBuf said;
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    lnv_strbuf_init(&said, NULL);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect opener";
    if (lnv_platform_create(ctx, &pd, &p) != LNV_OK) return 1;
    lnv_sleep_ns(300 * LNV_NS_PER_MS);           /* the window comes late: nothing may be lost until somebody asks */
    while (lnv_time_now_ns() < end) {
        LnvEvent e;
        uint32_t i;
        if (!lnv_platform_wait_event(p, 50 * LNV_NS_PER_MS, &e) || e.type != LNV_EVENT_OPEN_FILES) continue;
        (void)lnv_strbuf_appendf(&said, "event %u\n", (unsigned)e.u.open_files.count);
        for (i = 0; i < e.u.open_files.count; ++i) (void)lnv_strbuf_appendf(&said, "%s\n", e.u.open_files.paths[i]);
        end = lnv_time_now_ns() + LNV_NS_PER_SEC;
    }
    (void)lnv_fs_write_all("/tmp/lnv-opened.txt", lnv_strbuf_cstr(&said), said.len, LNV_FS_REPLACE);
    lnv_platform_destroy(p);
    lnv_strbuf_destroy(&said);
    lnv_context_destroy(ctx);
    return 0;
}
