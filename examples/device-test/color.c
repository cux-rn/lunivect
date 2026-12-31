/*
 * See color.h. What a window has to do for wide colours is in main.c, and is one call; the rest here is ordinary drawing with colours that
 * lie outside of sRGB.
 * SPDX-License-Identifier: MIT
 */
#include "color.h"

#include "lunivect/core/color_ops.h"
#include "lunivect/core/files.h"
#include "lunivect/core/thread.h"
#include "lunivect/render2d.h"
#include "lunivect/render2d_effects.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ==== What the standards say ================================================================== */

#define DT_WHITE_NITS 203.0                  /* BT.2408: the white of ordinary pictures in an HDR film */

static const double k_from_2020[3][3] = {{1.660491, -0.587641, -0.072850}, {-0.124550, 1.132900, -0.008349}, {-0.018151, -0.100579, 1.118730}};
static const double k_to_p3[3][3] = {{0.822462, 0.177538, 0.0}, {0.033194, 0.966806, 0.0}, {0.017083, 0.072397, 0.910520}};

static void convert(const double m[3][3], const double in[3], double out[3])
{
    uint32_t i;
    for (i = 0u; i < 3u; ++i) out[i] = m[i][0] * in[0] + m[i][1] * in[1] + m[i][2] * in[2];
}

static double srgb_to_light(double v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static double light_to_srgb(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055; }

/* SMPTE ST 2084: light in cd/m2 to the value that is stored. */
static double pq_code(double nits)
{
    const double y = pow(nits > 0.0 ? nits / 10000.0 : 0.0, 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}

static double brightness_2020(const double c[3]) { return 0.2627 * c[0] + 0.6780 * c[1] + 0.0593 * c[2]; }

/* BT.2100, HLG as a display with 1000 cd/m2 shows it: back to the light of the scene, then the curve of the camera. */
static void hlg_code(const double nits[3], double out[3])
{
    const double shown = brightness_2020(nits) / 1000.0;
    const double scene = shown > 0.0 ? pow(shown, -0.2 / 1.2) : 0.0;
    uint32_t i;
    for (i = 0u; i < 3u; ++i) {
        const double e = nits[i] / 1000.0 * scene;
        out[i] = e <= 1.0 / 12.0 ? sqrt(3.0 * (e > 0.0 ? e : 0.0)) : 0.17883277 * log(12.0 * e - 0.28466892) + 0.55991073;
    }
}

/* ==== The film ================================================================================ */

/* Light in cd/m2, in the primaries of BT.2020: a grey, the white of ordinary pictures, three times that, and a red that no screen has. */
static const double k_patch[DT_HDR_PATCHES][3] = {{50.0, 50.0, 50.0}, {203.0, 203.0, 203.0}, {609.0, 609.0, 609.0}, {203.0, 0.0, 0.0}};

#define PATCH_TOP 0.79
#define PATCH_BOTTOM 0.96
#define PATCH_INSET 0.03
#define GROUND 0.72
#define SUN 0.08
#define GLOW 0.34

LnvVec2 dt_hdr_patch(uint32_t patch, double out_light[3])
{
    uint32_t i;
    convert(k_from_2020, k_patch[patch % DT_HDR_PATCHES], out_light);
    for (i = 0u; i < 3u; ++i) out_light[i] /= DT_WHITE_NITS;
    return lnv_vec2(((float)(patch % DT_HDR_PATCHES) + 0.5f) / (float)DT_HDR_PATCHES, (float)(PATCH_TOP + PATCH_BOTTOM) * 0.5f);
}

/* Y, Cb and Cr as they are stored in the upper 10 of 16 bits. */
static void hdr_codes(const double nits[3], uint32_t curve, uint16_t out[3])
{
    static const double zero[3] = {64.0, 512.0, 512.0}, scale[3] = {876.0, 896.0, 896.0};
    double e[3], v[3];
    uint32_t i;
    if (curve == DT_HDR_HLG) hlg_code(nits, e);
    else for (i = 0u; i < 3u; ++i) e[i] = pq_code(nits[i]);
    v[0] = brightness_2020(e);
    v[1] = (e[2] - v[0]) / 1.8814;
    v[2] = (e[0] - v[0]) / 1.4746;
    for (i = 0u; i < 3u; ++i) {
        const double code = zero[i] + scale[i] * v[i] + 0.5;
        out[i] = (uint16_t)((uint32_t)(code < 4.0 ? 4.0 : code > 1019.0 ? 1019.0 : code) << 6);
    }
}

void dt_hdr_picture(uint32_t at, uint32_t curve, uint8_t *luma, size_t luma_stride, uint8_t *chroma, size_t chroma_stride)
{
    /* There and back again, so that the end fits the beginning. */
    const double turn = 2.0 * (double)(at % DT_HDR_FRAMES) / (double)DT_HDR_FRAMES, t = turn < 1.0 ? turn : 2.0 - turn;
    const double sx = 0.18 + 0.64 * t, sy = 0.42 - 0.24 * sin(3.14159265358979 * t);
    static const double earth[3] = {8.0, 40.0, 6.0};
    uint16_t patch[DT_HDR_PATCHES][3], ground[3], sky_code[3], code[3];
    uint32_t x, y, i;
    hdr_codes(earth, curve, ground);
    for (i = 0u; i < DT_HDR_PATCHES; ++i) hdr_codes(k_patch[i], curve, patch[i]);
    for (y = 0u; y < DT_HDR_H; ++y) {
        const double fy = ((double)y + 0.5) / DT_HDR_H, down = fy / GROUND;
        const double sky[3] = {10.0 + 90.0 * down, 25.0 + 30.0 * down, 90.0 - 60.0 * down};
        uint16_t *luma_row = (uint16_t *)(void *)(luma + (size_t)y * luma_stride);
        uint16_t *chroma_row = (uint16_t *)(void *)(chroma + (size_t)(y / 2u) * chroma_stride);
        hdr_codes(sky, curve, sky_code);
        for (x = 0u; x < DT_HDR_W; ++x) {
            const double fx = ((double)x + 0.5) / DT_HDR_W;
            const uint16_t *now = sky_code;
            if (fy > GROUND) {
                const double in = fx * DT_HDR_PATCHES;
                const uint32_t which = (uint32_t)in;
                const double across = (in - which) / DT_HDR_PATCHES;
                now = fy >= PATCH_TOP && fy <= PATCH_BOTTOM && across >= PATCH_INSET && across <= 1.0 / DT_HDR_PATCHES - PATCH_INSET ? patch[which] : ground;
            } else {
                const double dx = (fx - sx) * ((double)DT_HDR_W / DT_HDR_H), dy = fy - sy, d = sqrt(dx * dx + dy * dy);
                if (d < GLOW) {
                    const double near = 1.0 - d / GLOW, glow = 320.0 * near * near * near;
                    double disc = (SUN - d) / 0.012, light[3];                     /* a soft edge: it is drawn larger than it is */
                    disc = disc < 0.0 ? 0.0 : disc > 1.0 ? 1.0 : disc;
                    light[0] = (sky[0] + glow) * (1.0 - disc) + 1000.0 * disc;
                    light[1] = (sky[1] + glow * 0.7) * (1.0 - disc) + 1000.0 * disc;
                    light[2] = (sky[2] + glow * 0.3) * (1.0 - disc) + 900.0 * disc;
                    hdr_codes(light, curve, code);
                    now = code;
                }
            }
            luma_row[x] = now[0];
            if ((x & 1u) != 0u || (y & 1u) != 0u) continue;
            chroma_row[x] = now[1];
            chroma_row[x + 1u] = now[2];
        }
    }
}

static LnvResult plane(LnvGpuDevice *gpu, LnvGpuFormat format, uint32_t w, uint32_t h, const uint8_t *px, LnvGpuTexture *out)
{
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData data;
    td.width = w;
    td.height = h;
    td.format = format;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    data.data = px;
    data.row_pitch = DT_HDR_W * 2u;
    return lnv_gpu_texture_create(gpu, &td, &data, out);
}

static void still_free(LnvGpuDevice *gpu, DtStill *s)
{
    uint32_t i;
    for (i = 0u; i < 2u; ++i) {
        if (s->planes[i].id != 0u) lnv_gpu_texture_destroy(gpu, s->planes[i]);
        s->planes[i].id = 0u;
    }
}

static LnvResult still_make(DtPages *p, uint32_t curve, DtStill *out)
{
    const LnvAllocator *a = lnv_context_allocator(p->ctx);
    const size_t row = DT_HDR_W * 2u, size = row * DT_HDR_H, half = row * (DT_HDR_H + 1u) / 2u;
    uint8_t *px = (uint8_t *)lnv_alloc(a, size + half, 16u);
    LnvResult r;
    if (px == NULL) return LNV_ERR_OUT_OF_MEMORY;
    dt_hdr_picture(DT_HDR_FRAMES / 4u, curve, px, row, px + size, row);
    r = plane(p->color.gpu, LNV_GPU_FORMAT_R16_UNORM, DT_HDR_W, DT_HDR_H, px, &out->planes[0]);
    if (r == LNV_OK) r = plane(p->color.gpu, LNV_GPU_FORMAT_RG16_UNORM, DT_HDR_W / 2u, DT_HDR_H / 2u, px + size, &out->planes[1]);
    if (r != LNV_OK) still_free(p->color.gpu, out);
    lnv_free(a, px, size + half, 16u);
    return r;
}

static LnvGpuYuvFrame still_frame(const DtStill *s, uint32_t curve)
{
    LnvGpuYuvFrame f;
    memset(&f, 0, sizeof(f));
    f.size = (uint32_t)sizeof(f);
    f.planes[0] = s->planes[0];
    f.planes[1] = s->planes[1];
    f.plane_count = 2u;
    f.layout = LNV_YUV_LAYOUT_P010;
    f.color_space.matrix = LNV_COLOR_MATRIX_BT2020_NCL;
    f.color_space.range = LNV_COLOR_RANGE_LIMITED;
    f.color_space.transfer = curve == DT_HDR_HLG ? LNV_COLOR_TRANSFER_HLG : LNV_COLOR_TRANSFER_PQ;
    f.primaries = LNV_COLOR_PRIMARIES_BT2020;
    f.hdr.mastering_max_nits = f.hdr.max_content_nits = 1000.0f;
    f.width = DT_HDR_W;
    f.height = DT_HDR_H;
    return f;
}

/* ==== What is drawn by hand =================================================================== */

#define VIVID 5u
#define LIGHTS 8u

static const float k_times[LIGHTS] = {1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f};

/* In Display P3; sRGB has none of them. */
static LnvColor vivid(uint32_t i)
{
    static const float c[VIVID][3] = {{1.0f, 0.0f, 0.0f}, {1.0f, 0.5f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.9f, 0.7f}, {1.0f, 0.1f, 0.55f}};
    return lnv_color_p3(c[i][0], c[i][1], c[i][2], 1.0f);
}

/* One bar for each: at the left the nearest colour that sRGB has, at the right the colour itself. */
static void vivid_draw(LnvCanvas *canvas, LnvRect b)
{
    const float h = b.h / (float)VIVID, half = floorf(b.w * 0.5f);
    uint32_t i;
    for (i = 0u; i < VIVID; ++i) {
        const LnvPaint plain = lnv_paint_solid(lnv_color_fit_srgb8(vivid(i))), wide = lnv_paint_wide(vivid(i));
        lnv_canvas_fill_rect(canvas, lnv_rect(b.x, b.y + (float)i * h, half, h), &plain);
        lnv_canvas_fill_rect(canvas, lnv_rect(b.x + half, b.y + (float)i * h, b.w - half, h), &wide);
    }
}

static void lights_draw(LnvCanvas *canvas, LnvRect b)
{
    const LnvColor white = {1.0f, 1.0f, 1.0f, 1.0f};
    const float w = b.w / (float)LIGHTS;
    uint32_t i;
    for (i = 0u; i < LIGHTS; ++i) {
        const LnvPaint light = lnv_paint_wide(lnv_color_light(white, k_times[i]));
        lnv_canvas_fill_rect(canvas, lnv_rect(b.x + (float)i * w, b.y, w, b.h), &light);
    }
}

static void draw_vivid(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect b, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);
    vivid_draw(canvas, b);
}

static void draw_lights(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect b, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);
    lights_draw(canvas, b);
}

/* ==== What the page says ====================================================================== */

static void color_say(DtPages *p, const char *path, const char *format, ...) LNV_PRINTF_FORMAT(3, 4);
static void color_say(DtPages *p, const char *path, const char *format, ...)
{
    char text[400];
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (n >= 0) dt_pages_say(p, path, text);
}

static const char *kind_name(LnvDisplayColor kind)
{
    static const char *const name[] = {"系统没有说", "只有普通颜色", "广色域", "HDR，能比白更亮"};
    return name[kind < LNV_ARRAY_COUNT(name) ? kind : 0u];
}

static const char *space_name(LnvGpuColorSpace space)
{
    static const char *const name[] = {"普通（sRGB）", "广色域（Display P3）", "广色域和 HDR（浮点）"};
    return name[space < LNV_ARRAY_COUNT(name) ? space : 0u];
}

void dt_color_tell(DtPages *p, const LnvWindowDisplayColor *d, LnvGpuColorSpace space)
{
    DtColor *c = &p->color;
    const bool other = !c->told || c->kind != d->kind || c->space != space;
    uint32_t i, last = 0u;
    bool bright;
    if (!other && c->headroom == d->headroom && c->most == d->max_headroom) return;
    c->told = true;
    c->kind = d->kind;
    c->space = space;
    c->headroom = d->headroom;
    c->most = d->max_headroom;
    color_say(p, "col.now", "屏幕：%s\n这个窗口现在用：%s\n最亮能到白的 %.2f 倍，这个屏幕最多 %.2f 倍", kind_name(d->kind), space_name(space),
              (double)d->headroom, (double)d->max_headroom);
    dt_pages_say(p, "col.vivid", space == LNV_GPU_COLOR_SPACE_SRGB ? "现在只有普通颜色：每一条左右两半一样。"
                                                                   : "每一条的中间应该看得出分界：右半边更鲜艳。左半边是普通颜色里最接近的。");
    for (i = 0u; i < LIGHTS; ++i) {
        if (k_times[i] <= d->headroom) last = i;
    }
    bright = space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR && last != 0u;
    dt_pages_say(p, "col.sun", bright ? "太阳应该比上面第一格的白亮得多，周围的光晕一圈一圈变暗，没有一道道的边。下面四块：灰；和第一格一样白；三倍亮的白；很红的红。"
                                      : "现在不能比白更亮，亮的地方都压到了白以内：太阳和第三块接近白，第二块比白暗一点。光晕应该一圈一圈变暗，没有一道道的边。");
    if (!bright) dt_pages_say(p, "col.lights", "现在不能比白更亮：八格一样白。");
    else if (last == LIGHTS - 1u) dt_pages_say(p, "col.lights", "八格应该一格比一格亮，第一格和普通的白一样。");
    else color_say(p, "col.lights", "到 %.4g 倍为止应该一格比一格亮，再往右的差不多一样亮。第一格和普通的白一样。", (double)k_times[last]);
    /* The system changes how much there is all the time; what is written down is where it went. */
    if (!other && d->headroom < c->written * 1.25f && d->headroom > c->written * 0.8f) return;
    c->written = d->headroom;
    dt_report_line(p->report, "颜色：屏幕%s，窗口用%s，余量 %.2f 倍，最多 %.2f 倍", kind_name(d->kind), space_name(space), (double)d->headroom,
                   (double)d->max_headroom);
}

/* ==== Playing it ============================================================================== */

static void film_still(DtPages *p, LnvResult why)
{
    DtColor *c = &p->color;
    LnvResult r = c->gpu == NULL ? LNV_ERR_UNSUPPORTED : LNV_OK;
    if (c->still.planes[0].id != 0u) return;
    if (r == LNV_OK) r = still_make(p, DT_HDR_PQ, &c->still);
    if (r == LNV_OK) {
        const LnvGpuYuvFrame f = still_frame(&c->still, DT_HDR_PQ);
        r = lnv_video_view_set_frame(p->ui, c->view, &f, DT_HDR_W, DT_HDR_H);
    }
    color_say(p, "col.film", r == LNV_OK ? "这里录不了 HDR 的短片，上面是程序自己画的一张（PQ，10 位）。" : "这里没有 HDR 的画面：%s", lnv_result_name(r));
    dt_report_line(p->report, "颜色：短片录不了：%s；自己画的一张：%s", lnv_result_name(why), lnv_result_name(r));
}

static void on_hdr_made(LnvUi *ui, void *user)
{
    DtPages *p = (DtPages *)user;
    DtColor *c = &p->color;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvResult r = c->film_result;
    LNV_UNUSED(ui);
    c->making = false;
    pd.gpu = c->gpu;
    pd.flags = LNV_MEDIA_PLAYER_LOOP;
    if (r == LNV_OK) r = lnv_media_source_open_fs(p->ctx, NULL, c->film_path, NULL, &c->source);
    if (r == LNV_OK) r = lnv_media_player_create(p->ctx, &pd, &c->player);
    if (r == LNV_OK) r = lnv_media_player_open(c->player, c->source);
    if (r == LNV_OK && c->open) r = lnv_media_player_play(c->player);
    if (r != LNV_OK) {
        lnv_media_player_destroy(c->player);
        lnv_media_source_destroy(c->source);
        c->player = NULL;
        c->source = NULL;
        film_still(p, r);
        return;
    }
    c->plays = c->open;
    dt_pages_say(p, "col.film", "一段短片，是这台设备刚刚自己录的（HLG，10 位）。这段短片每秒 60 帧，太阳应该走得很顺。");
    dt_report_line(p->report, "颜色：短片录好了，用了 %.0f 毫秒", (double)(lnv_time_now_ns() - c->making_ns) / 1e6);
}

static void hdr_thread(void *user)
{
    DtPages *p = (DtPages *)user;
    p->color.film_result = p->color.record(p->color.film_path);
    (void)lnv_ui_post(p->ui, on_hdr_made, p);
}

void dt_color_open(DtPages *p, bool open)
{
    DtColor *c = &p->color;
    LnvResult r = LNV_ERR_UNSUPPORTED;
    if (c->open == open) return;
    c->open = open;
    c->last_shown_ns = 0;
    if (open) {
        c->opened_ns = lnv_time_now_ns();
        c->late_count = 0u;
    }
    if (!open) {
        dt_film_tell(p->report, &c->seen, "颜色：短片");
        dt_color_late(p);
    }
    dt_film_begin(&c->seen, DT_HDR_FRAMES, DT_HDR_FPS);
    if (c->player != NULL) {
        r = open ? lnv_media_player_play(c->player) : lnv_media_player_pause(c->player);
        c->plays = open && r == LNV_OK;
        return;
    }
    if (!open || c->making || c->still.planes[0].id != 0u || c->gpu == NULL) return;
    if (c->record != NULL && c->film_path[0] != '\0' && c->film_thread == NULL) {
        dt_pages_say(p, "col.film", "正在录一段短片……");
        c->making = true;
        c->making_ns = lnv_time_now_ns();
        r = lnv_thread_create(lnv_context_allocator(p->ctx), hdr_thread, p, "hdr-film", &c->film_thread);
        if (r != LNV_OK) c->making = false;
    }
    if (r != LNV_OK) film_still(p, r);
}

bool dt_color_frame(DtPages *p, uint64_t frame, int64_t present_ns)
{
    DtColor *c = &p->color;
    LnvMediaPresentedFrame f;
    if (c->player == NULL || !c->plays || lnv_media_player_acquire_frame(c->player, present_ns, &f) != LNV_OK) return false;
    if (f.changed && f.has_frame) {
        (void)lnv_video_view_set_frame(p->ui, c->view, &f.yuv, f.display_width, f.display_height);
        c->shown = f.yuv;
        c->shown_at_ns = f.pts_ns;
        c->pictures += 1u;
        if (c->pictures == 1u) {
            c->is_hdr = f.yuv.layout == LNV_YUV_LAYOUT_P010 && f.yuv.color_space.transfer == LNV_COLOR_TRANSFER_HLG &&
                        f.yuv.primaries == LNV_COLOR_PRIMARIES_BT2020;
            dt_report_line(p->report, "颜色：短片：%s，%s，曲线 %u，原色 %u，矩阵 %u", f.zero_copy ? "不经过 CPU" : "经过 CPU",
                           f.yuv.layout == LNV_YUV_LAYOUT_P010 ? "10 位" : "8 位", f.yuv.color_space.transfer, f.yuv.primaries, f.yuv.color_space.matrix);
        }
    }
    if (c->pictures != 0u) dt_film_drawn(&c->seen, frame, c->shown_at_ns);
    return true;
}

/* Later than the next refresh at 60 Hz would be, or two at 120. */
#define LATE_NS (20 * LNV_NS_PER_MS)
#define LATE_LOOK_NS (3 * LNV_NS_PER_SEC)

static void look_for_late(DtPages *p, uint64_t frame, int64_t given_ns, int64_t shown_ns)
{
    DtColor *c = &p->color;
    const double built = p->built_ms != NULL ? *p->built_ms : 0.0;
    const int64_t gap = c->last_shown_ns != 0 ? shown_ns - c->last_shown_ns : 0;
    if (gap >= LATE_NS && shown_ns - c->opened_ns < LATE_LOOK_NS && c->late_count < LNV_ARRAY_COUNT(c->late)) {
        const uint32_t i = c->late_count++;
        c->late[i].at_ns = shown_ns - c->opened_ns;
        c->late[i].gap_ns = gap;
        c->late[i].given_gap_ns = given_ns - c->last_given_ns;
        c->late[i].unseen = frame > c->last_frame ? (uint32_t)(frame - c->last_frame - 1u) : 0u;
        c->late[i].headroom = c->headroom;
        c->late[i].built_ms = built - c->built_before_ms;
        c->late[i].space = c->space;
    }
    c->last_frame = frame;
    c->last_given_ns = given_ns;
    c->built_before_ms = built;
}

void dt_color_late(DtPages *p)
{
    DtColor *c = &p->color;
    uint32_t i;
    for (i = 0u; i < c->late_count; ++i) {
        dt_report_line(p->report, "颜色：打开或拨开关后 %.2f 秒慢了：隔 %.1f 毫秒，我们交出去隔 %.1f 毫秒，中间画了没显示 %u 帧，建管线 %.0f 毫秒，那时余量 %.2f 倍、窗口%s", (double)c->late[i].at_ns / 1e9,
                       (double)c->late[i].gap_ns / 1e6, (double)c->late[i].given_gap_ns / 1e6, c->late[i].unseen, c->late[i].built_ms, (double)c->late[i].headroom, space_name(c->late[i].space));
    }
    c->late_count = 0u;
}

void dt_color_shown(DtPages *p, uint64_t frame, int64_t given_ns, int64_t shown_ns)
{
    DtColor *c = &p->color;
    if (!c->plays) return;
    dt_film_shown(&c->seen, frame, shown_ns);
    look_for_late(p, frame, given_ns, shown_ns);
    if (c->last_shown_ns != 0 && shown_ns > c->last_shown_ns) {
        const int64_t gap = shown_ns - c->last_shown_ns;
        if (gap > c->worst_gap_ns) c->worst_gap_ns = gap;
        c->gaps_ns += gap;
        c->gaps += 1u;
    }
    c->last_shown_ns = shown_ns;
}

/* ==== Reading it back ========================================================================= */

#define PROOF_W 256u
#define PROOF_H 384u
#define PROOF_ROW 2048u
#define PROOF_LIGHT 8.0f                     /* what the target can show: none of it is pressed together */
#define FILMS 3u

typedef struct Proof {
    DtPages *p;
    DtColorProof *out;
    const uint8_t *half, *bytes;             /* linear, as for a window with HDR; and as for one with Display P3 */
} Proof;

static double from_half(const uint8_t *at)
{
    const uint32_t h = (uint32_t)at[0] | (uint32_t)at[1] << 8u, e = h >> 10u & 31u, m = h & 1023u;
    const double v = e == 0u ? ldexp((double)m, -24) : ldexp((double)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

/* `fine`: how far a value may be off, as a part of it; and a little more, for what is near 0. */
static void compare(Proof *f, const char *what, uint32_t which, double got, double want, double fine, double least)
{
    const double off = fabs(got - want) / (least + fine * fabs(want));
    DtColorProof *o = f->out;
    o->looked += 1u;
    if (!(off <= 1.0)) {
        o->wrong += 1u;
        if (o->wrong <= 12u) dt_report_line(f->p->report, "颜色：读回：%s第 %u 块是 %.4f，应该是 %.4f", what, which + 1u, got, want);
    }
    if (off > o->worst) {
        o->worst = off;
        (void)snprintf(o->at, sizeof(o->at), "%s第 %u 块：%.4f，应该是 %.4f", what, which + 1u, got, want);
    }
}

static void compare_light(Proof *f, const char *what, uint32_t which, uint32_t x, uint32_t y, const double want[3], double fine)
{
    const uint8_t *at = f->half + (size_t)y * PROOF_ROW + (size_t)x * 8u;
    uint32_t k;
    for (k = 0u; k < 3u; ++k) compare(f, what, which, from_half(at + k * 2u), want[k], fine, fine);
}

/* In a window with Display P3: more than it has is cut off, and 1 of 255 is what rounding may do. */
static void compare_p3(Proof *f, const char *what, uint32_t which, uint32_t x, uint32_t y, const double light[3])
{
    const uint8_t *at = f->bytes + (size_t)y * PROOF_ROW + (size_t)x * 4u;
    double p3[3];
    uint32_t k;
    convert(k_to_p3, light, p3);
    for (k = 0u; k < 3u; ++k) {
        const double v = p3[k] < 0.0 ? 0.0 : p3[k] > 1.0 ? 1.0 : p3[k];
        compare(f, what, which, (double)at[k], light_to_srgb(v) * 255.0, 0.0, 1.6);
    }
}

static void proof_draw(LnvCanvas *canvas, const LnvGpuYuvFrame *films, uint32_t film_count)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    const LnvFilterOp blur = lnv_filter_blur(5.0f);
    const LnvColor white = {1.0f, 1.0f, 1.0f, 1.0f};
    const LnvPaint bright = lnv_paint_wide(lnv_color_light(white, 4.0f));
    uint32_t i;
    vivid_draw(canvas, lnv_rect(0.0f, 0.0f, 128.0f, 80.0f));
    lights_draw(canvas, lnv_rect(128.0f, 0.0f, 128.0f, 32.0f));
    layer.bounds = lnv_rect(128.0f, 32.0f, 128.0f, 64.0f);
    layer.filters = &blur;
    layer.filter_count = 1u;
    lnv_canvas_push_layer(canvas, &layer);
    lnv_canvas_fill_rect(canvas, lnv_rect(160.0f, 40.0f, 64.0f, 48.0f), &bright);
    lnv_canvas_pop(canvas);
    for (i = 0u; i < film_count; ++i) {
        lnv_canvas_draw_yuv(canvas, &films[i], lnv_rect(0.0f, 96.0f * (float)(i + 1u), 170.0f, 96.0f), lnv_color8(255u, 255u, 255u, 255u),
                            LNV_CANVAS_SAMPLING_LINEAR);
    }
}

static void proof_compare(Proof *f, uint32_t film_count)
{
    static const char *const film[FILMS] = {"PQ 的画面", "HLG 的画面", "录的短片"};
    static const double fine[FILMS] = {0.025, 0.025, 0.06};        /* one step of 10 bits is 1 %; the film has been compressed */
    double want[3];
    uint32_t i, k;
    for (i = 0u; i < VIVID; ++i) {
        const LnvColor c = vivid(i);
        const LnvColor8 plain = lnv_color_fit_srgb8(c);
        const uint32_t y = i * 16u + 8u;
        want[0] = srgb_to_light(plain.r / 255.0);
        want[1] = srgb_to_light(plain.g / 255.0);
        want[2] = srgb_to_light(plain.b / 255.0);
        compare_light(f, "普通颜色", i, 32u, y, want, 0.006);
        compare_p3(f, "普通颜色（P3）", i, 32u, y, want);
        want[0] = (double)c.r;
        want[1] = (double)c.g;
        want[2] = (double)c.b;
        compare_light(f, "P3 的颜色", i, 96u, y, want, 0.006);
        compare_p3(f, "P3 的颜色（P3）", i, 96u, y, want);
    }
    for (i = 0u; i < LIGHTS; ++i) {
        want[0] = want[1] = want[2] = (double)k_times[i];
        compare_light(f, "比白亮的", i, 128u + i * 16u + 8u, 16u, want, 0.006);
        compare_p3(f, "比白亮的（P3）", i, 128u + i * 16u + 8u, 16u, want);
    }
    want[0] = want[1] = want[2] = 4.0;
    compare_light(f, "模糊以后", 0u, 192u, 64u, want, 0.01);
    for (i = 0u; i < film_count; ++i) {
        for (k = 0u; k < DT_HDR_PATCHES; ++k) {
            const LnvVec2 at = dt_hdr_patch(k, want);
            compare_light(f, film[i], k, (uint32_t)(at.x * 170.0f), 96u * (i + 1u) + (uint32_t)(at.y * 96.0f), want, fine[i]);
        }
    }
}

bool dt_color_prove(DtPages *p, DtColorProof *out, const char **out_why)
{
    LnvGpuDevice *gpu = p->color.gpu;
    const LnvAllocator *a = lnv_context_allocator(p->ctx);
    const size_t size = (size_t)PROOF_ROW * PROOF_H;
    LnvRender2D *r2d = NULL;
    LnvGpuTexture drawn = {0u}, linear = {0u}, p3 = {0u};
    LnvGpuBuffer back = {0u};
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd;
    LnvRender2DTarget rt;
    LnvRender2DOutputDesc od = lnv_render2d_output_desc_default();
    LnvGpuTextureRegion region;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvCanvas *canvas = NULL;
    LnvGpuYuvFrame films[FILMS];
    DtStill still[2];
    Proof f;
    uint8_t *px = NULL;
    uint32_t count = 0u;
    bool framed = false;
    LnvResult r;
    const char *why = "没有显卡";
    memset(out, 0, sizeof(*out));
    memset(still, 0, sizeof(still));
    memset(films, 0, sizeof(films));
    memset(&bd, 0, sizeof(bd));
    memset(&rt, 0, sizeof(rt));
    memset(&region, 0, sizeof(region));
    r = gpu == NULL ? LNV_ERR_UNSUPPORTED : LNV_OK;
    if (r == LNV_OK) {
        why = "建画布";
        r = lnv_render2d_create(gpu, NULL, &r2d);
    }
    td.width = PROOF_W;
    td.height = PROOF_H;
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    if (r == LNV_OK) r = lnv_gpu_texture_create(gpu, &td, NULL, &drawn);
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    if (r == LNV_OK) r = lnv_gpu_texture_create(gpu, &td, NULL, &linear);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    if (r == LNV_OK) r = lnv_gpu_texture_create(gpu, &td, NULL, &p3);
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)size * 2u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (r == LNV_OK) r = lnv_gpu_buffer_create(gpu, &bd, NULL, &back);
    if (r == LNV_OK) {
        why = "传画面";
        r = still_make(p, DT_HDR_PQ, &still[0]);
        if (r == LNV_OK) r = still_make(p, DT_HDR_HLG, &still[1]);
        films[0] = still_frame(&still[0], DT_HDR_PQ);
        films[1] = still_frame(&still[1], DT_HDR_HLG);
        count = 2u;
        if (p->color.is_hdr) films[count++] = p->color.shown;      /* still what the player shows: see dt_color_frame */
    }
    if (r == LNV_OK) {
        why = "画";
        r = lnv_gpu_begin_frame(gpu, NULL);
        framed = r == LNV_OK;
    }
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = drawn;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    rt.content_scale = 1.0f;
    rt.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
    rt.headroom = PROOF_LIGHT;
    if (r == LNV_OK) r = lnv_render2d_begin(r2d, &rt, &canvas);
    if (r == LNV_OK) {
        LnvResult drew;
        proof_draw(canvas, films, count);
        drew = lnv_canvas_error(canvas);
        r = lnv_render2d_end(r2d, canvas, NULL);
        if (r == LNV_OK) r = drew;
    }
    od.source = drawn;
    od.target = linear;
    od.color_space = LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    od.headroom = PROOF_LIGHT;
    if (r == LNV_OK) {
        why = "换算";
        r = lnv_render2d_output(r2d, NULL, &od);
    }
    od.target = p3;
    od.color_space = LNV_GPU_COLOR_SPACE_DISPLAY_P3;
    if (r == LNV_OK) r = lnv_render2d_output(r2d, NULL, &od);
    region.width = PROOF_W;
    region.height = PROOF_H;
    if (r == LNV_OK) {
        why = "读回";
        r = lnv_gpu_acquire_command_buffer(gpu, &cmd);
    }
    if (r == LNV_OK) {
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, linear, &region, back, 0u, PROOF_ROW);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, p3, &region, back, size, PROOF_ROW);
        r = lnv_gpu_submit(gpu, cmd);
    }
    if (framed) {
        const LnvResult ended = lnv_gpu_end_frame(gpu);
        if (r == LNV_OK) r = ended;
    }
    if (r == LNV_OK) r = lnv_gpu_wait_idle(gpu);
    if (r == LNV_OK) {
        px = (uint8_t *)lnv_alloc(a, size * 2u, 16u);
        r = px == NULL ? LNV_ERR_OUT_OF_MEMORY : lnv_gpu_buffer_read(gpu, back, 0u, px, (uint64_t)size * 2u);
    }
    if (r == LNV_OK) {
        f.p = p;
        f.out = out;
        f.half = px;
        f.bytes = px + size;
        proof_compare(&f, count);
    } else {
        dt_report_line(p->report, "颜色：读回停在“%s”：%s", why, lnv_result_name(r));
    }
    if (px != NULL) lnv_free(a, px, size * 2u, 16u);
    if (gpu != NULL) {
        still_free(gpu, &still[0]);
        still_free(gpu, &still[1]);
        if (back.id != 0u) lnv_gpu_buffer_destroy(gpu, back);
        if (p3.id != 0u) lnv_gpu_texture_destroy(gpu, p3);
        if (linear.id != 0u) lnv_gpu_texture_destroy(gpu, linear);
        if (drawn.id != 0u) lnv_gpu_texture_destroy(gpu, drawn);
    }
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (out_why != NULL) *out_why = why;
    return r == LNV_OK;
}

/* ==== Making it =============================================================================== */

static void on_wide(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    LnvValue v;
    if (lnv_node_get(ui, e->current, LNV_PROP_CHECKED, &v) != LNV_OK || v.type != LNV_VALUE_BOOL) return;
    dt_color_wide(p, v.u.b);
}

void dt_color_wide(DtPages *p, bool wide)
{
    DtColor *c = &p->color;
    c->narrow = !wide;
    c->last_shown_ns = c->worst_gap_ns = c->gaps_ns = 0;
    c->gaps = 0u;
    dt_color_late(p);
    c->opened_ns = lnv_time_now_ns();          /* from here on everything is new again */
    if (p->colors != NULL) p->colors(p->user, wide && c->open);
}

LnvResult dt_color_register(DtPages *p) { return lnv_ui_register_handler(p->ui, "onWide", on_wide, p); }

void dt_color_begin(DtPages *p)
{
    dt_pages_say(p, "col.now", "还没有问过屏幕");
    dt_pages_say(p, "col.vivid", "");
    dt_pages_say(p, "col.lights", "");
    dt_pages_say(p, "col.sun", "");
    dt_pages_say(p, "col.film", "");
}

LnvResult dt_color_create(DtPages *p)
{
    const LnvNode root = lnv_ui_root(p->ui);
    LnvResult r = lnv_ui_canvas_set_draw(p->ui, lnv_ui_find(p->ui, root, "vivid"), draw_vivid, p);
    p->color.view = lnv_ui_find(p->ui, root, "hdr");
    return r == LNV_OK ? lnv_ui_canvas_set_draw(p->ui, lnv_ui_find(p->ui, root, "lights"), draw_lights, p) : r;
}

void dt_color_set(DtPages *p, LnvGpuDevice *gpu, const char *film, LnvResult (*record)(const char *path))
{
    DtColor *c = &p->color;
    c->gpu = gpu;
    c->record = record;
    if (film == NULL || strlen(film) >= sizeof(c->film_path)) c->film_path[0] = '\0';
    else memcpy(c->film_path, film, strlen(film) + 1u);
}

void dt_color_lost(DtPages *p, bool lost)
{
    DtColor *c = &p->color;
    const bool had = c->still.planes[0].id != 0u;
    if (c->player != NULL) {
        c->is_hdr = false;
        (void)(lost ? lnv_media_player_on_device_lost(c->player) : lnv_media_player_on_device_restored(c->player));
    } else if (lost) {
        if (!had) return;
        (void)lnv_video_view_set_frame(p->ui, c->view, NULL, 0u, 0u);
        still_free(c->gpu, &c->still);
        c->again = true;
    } else if (c->again) {
        c->again = false;
        film_still(p, LNV_ERR_DEVICE_LOST);
    }
}

void dt_color_end(DtPages *p)
{
    DtColor *c = &p->color;
    if (c->film_thread != NULL) lnv_thread_join(c->film_thread);
    if (c->view.id != 0u) (void)lnv_video_view_set_frame(p->ui, c->view, NULL, 0u, 0u);
    lnv_media_player_destroy(c->player);
    lnv_media_source_destroy(c->source);
    if (c->gpu != NULL) still_free(c->gpu, &c->still);
    if (c->film_path[0] != '\0') (void)lnv_fs_remove(c->film_path);
    memset(c, 0, sizeof(*c));
}
