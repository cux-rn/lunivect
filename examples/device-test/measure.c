/*
 * See measure.h.
 * SPDX-License-Identifier: MIT
 */
#include "measure.h"

#include "lunivect/core/files.h"

#include "bench_session.h"
#include "device.h"

#include <stdio.h>
#include <string.h>

static struct {
    BsRun run;
    DtReport *report;
    LnvStrBuf path, text;        /* the file, and what will be in it */
    DtDevice device;
    bool begun, good;
} dm;

/* On one thread after the other, never on two at once. */
static void dm_line(void *user, const char *text)
{
    LNV_UNUSED(user);
    printf("BENCH %s\n", text);
    (void)fflush(stdout);
    dt_report_line(dm.report, "%s", text);
    (void)lnv_strbuf_appendf(&dm.text, "%s\n", text);
    /* All of it each time: a device that gets too hot or is unplugged leaves what there was. */
    (void)lnv_fs_write_all(lnv_strbuf_cstr(&dm.path), lnv_strbuf_cstr(&dm.text), dm.text.len, 0u);
}

static const char *dm_warmth(void *user)
{
    LNV_UNUSED(user);
    dt_device_read(&dm.device);
    return dm.device.heat;
}

static void dm_done(void *user, bool good)
{
    LNV_UNUSED(user);
    dm.good = good;
    dt_report_line(dm.report, "量完了：%s", good ? "没有出错" : "出了错");
    printf("DEVICE-TEST done %s\n", good ? "0 problems" : "1 problems");       /* what the scripts wait for */
    (void)fflush(stdout);
    lnv_app_quit(dm.run.app);
}

LnvResult dt_measure_begin(LnvContext *ctx, LnvApp *app, LnvWindow *win, DtReport *report, const char *folder, const char *arguments)
{
    LnvResult r;
    memset(&dm, 0, sizeof(dm));
    dm.report = report;
    lnv_strbuf_init(&dm.path, lnv_default_allocator());
    lnv_strbuf_init(&dm.text, lnv_default_allocator());
    dm.begun = true;
    r = lnv_strbuf_appendf(&dm.path, "%s/%s", folder, DT_MEASURE_FILE_NAME);
    if (r != LNV_OK) return r;
    dt_device_read(&dm.device);
    dt_report_line(report, "只量帧时间：%s；温度 %s，低电量模式%s", arguments, dm.device.heat, dm.device.low_power ? "开" : "关");
    dm.run.ctx = ctx;
    dm.run.app = app;
    dm.run.win = win;
    dm.run.line = dm_line;
    dm.run.warmth = dm_warmth;
    dm.run.done = dm_done;
    (void)lnv_platform_set_keep_awake(lnv_app_platform(app), LNV_KEEP_AWAKE_DISPLAY);
    return bs_start(&dm.run, arguments);
}

bool dt_measure_end(void)
{
    if (dm.begun) {
        bs_end(&dm.run);
        lnv_strbuf_destroy(&dm.path);
        lnv_strbuf_destroy(&dm.text);
        dm.begun = false;
    }
    return dm.good;
}
