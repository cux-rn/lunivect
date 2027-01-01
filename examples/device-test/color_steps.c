/*
 * --self-test: the page for colours (RFC-0055). What the window has is compared with what the display says it has, and what is drawn with
 * what the standards say. What is not looked at: how it looks on the glass.
 * SPDX-License-Identifier: MIT
 */
#include "color.h"

#include <string.h>

#define DT_COLOR_PATIENCE_MS 60000u         /* a simulator records without the encoder of a device */

/* What a window with lnv_window_color_auto has on such a display, while something on it is brighter than white. GLES has only the colours. */
static LnvGpuColorSpace wanted(const DtColor *c)
{
    LnvGpuCaps caps = lnv_gpu_caps_init();
    if (c->gpu == NULL || lnv_gpu_device_caps(c->gpu, &caps) != LNV_OK) return LNV_GPU_COLOR_SPACE_SRGB;
    if (c->kind == LNV_DISPLAY_COLOR_HDR && caps.hdr_output) return LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    return c->kind >= LNV_DISPLAY_COLOR_WIDE && (caps.features & LNV_GPU_FEAT_WIDE_SWAPCHAIN) != 0u ? LNV_GPU_COLOR_SPACE_DISPLAY_P3
                                                                                                    : LNV_GPU_COLOR_SPACE_SRGB;
}

/* While the film plays: how long no new frame was shown, since the switch was turned. */
static void gaps(DtPages *p, const char *what)
{
    const DtColor *c = &p->color;
    if (c->gaps == 0u) return;
    dt_report_line(p->report, "颜色：%s：%u 帧，平均隔 %.1f 毫秒，最长隔 %.1f 毫秒", what, c->gaps, (double)c->gaps_ns / c->gaps / 1e6,
                   (double)c->worst_gap_ns / 1e6);
}

DtSystemStep dt_color_step(DtPages *p, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what))
{
    DtColor *c = &p->color;
    DtColorProof proof;
    DtSystemStep s;
    uint32_t i;
    memset(&s, 0, sizeof(s));
    s.wait_ms = 200u;
    switch (step) {
    case 0u:                                                   /* the film is there, or cannot be */
        if (c->pictures == 0u && c->still.planes[0].id == 0u && waited_ms < DT_COLOR_PATIENCE_MS) {
            s.stay = true;
            break;
        }
        expect(c->pictures != 0u || c->still.planes[0].id != 0u, "有 HDR 的画面");
        if (c->pictures != 0u) expect(c->is_hdr, "短片是 10 位的 HLG，系统解出来还知道是");
        s.wait_ms = 2000u;                                     /* the system gives the light bit by bit */
        break;
    case 1u:
        if (!dt_step_wait(&s, c->told && c->space == wanted(c), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(c->told && c->space == wanted(c), "窗口用上了屏幕有的颜色");
        gaps(p, "用上以后");
        dt_color_late(p);
        if (p->sys.window != NULL) {
            LnvWindowDisplayColor d = lnv_window_display_color_init();
            const int64_t from = lnv_time_now_ns();
            for (i = 0u; i < 200u; ++i) (void)lnv_platform_window_display_color(p->sys.platform, p->sys.window, &d);
            dt_report_line(p->report, "颜色：问一次屏幕 %.1f 微秒", (double)(lnv_time_now_ns() - from) / 200.0 / 1e3);
        }
        s.shot = "color";
        break;
    case 2u:
        dt_film_begin(&c->seen, DT_HDR_FRAMES, DT_HDR_FPS);    /* not the frame that was slow because of the picture */
        s.wait_ms = c->pictures != 0u ? DT_FILM_LOOK_MS : 0u;
        break;
    case 3u:
        if (c->pictures != 0u) {
            s.wait_ms = DT_FILM_LOOK_MS;
            s.stay = dt_film_again(&c->seen, waited_ms / DT_FILM_LOOK_MS);
            if (s.stay) break;
            dt_film_tell(p->report, &c->seen, "自检：HDR 短片");
            if (!p->simulated) expect(dt_film_whole(&c->seen), "HDR 短片每一张都看得见");
        }
        s.wait_ms = 100u;
        break;
    case 4u:
        dt_color_wide(p, false);
        s.wait_ms = 1000u;
        break;
    case 5u:
        if (!dt_step_wait(&s, c->space == LNV_GPU_COLOR_SPACE_SRGB, waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(c->space == LNV_GPU_COLOR_SPACE_SRGB, "关掉以后又是普通的窗口");
        gaps(p, "关掉");
        dt_color_late(p);
        dt_color_wide(p, true);
        s.wait_ms = 2000u;
        break;
    case 6u:
        if (!dt_step_wait(&s, c->space == wanted(c), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(c->space == wanted(c), "再打开又用上了");
        gaps(p, "再打开");
        dt_color_late(p);
        if (!dt_color_prove(p, &proof, NULL)) {
            expect(false, "颜色画得出来，读得回来");
            break;
        }
        dt_report_line(p->report, "颜色：读回 %u 个数，%u 个不对；最差的用掉允许误差的 %.0f%%：%s", proof.looked, proof.wrong, proof.worst * 100.0, proof.at);
        expect(proof.wrong == 0u, "画出来的数和标准算的一样");
        break;
    default: s.done = true; break;
    }
    return s;
}
