/*
 * Lunivect UI tests - drawings as icons and as the source of an Image (T6-PAR-11, RFC-0056 §6).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "widgets/widget_common.h"
#include "ui_gpu.h"
#include "lnv_test.h"
#include "../render2d/lnvd_writer.h"

#include "lunivect/ui_workbench.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { DU_W = 128, DU_H = 128, DU_PITCH = 512 };

typedef struct DuFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvNode page;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
} DuFx_;

static bool du_open(DuFx_ *f)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    cd.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK | LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL)
    {
        LnvGpuDeviceDesc dd = ui_test_gpu_desc();
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) return false;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = DU_W;
        td.height = DU_H;
        td.mip_levels = td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)DU_PITCH * DU_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK || lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) return false;
        f->px = (uint8_t *)calloc(DU_PITCH, DU_H);
        ud.render2d = f->r2d;
    }
#else
    return false;
#endif
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->page));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->page));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->page, LNV_PROP_WIDTH, lnv_length_dp((float)DU_W)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->page, LNV_PROP_HEIGHT, lnv_length_dp((float)DU_H)));
    {
        LnvValue paper = lnv_value_brush(lnv_paint_solid(lnv_color8(255, 255, 255, 255)));
        LNV_CHECK_OK(lnv_node_set(f->ui, f->page, LNV_PROP_BACKGROUND, &paper));
    }
    return true;
}

static void du_close(DuFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
}

static void du_frame(DuFx_ *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget target;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion region;
    f->now_ns += 500 * LNV_NS_PER_MS;
    fi.width = (float)DU_W;
    fi.height = (float)DU_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = f->tex;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.clear_color = lnv_color8(255, 255, 255, 255);
    target.content_scale = 1.0f;
    target.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_render2d_begin(f->r2d, &target, &canvas));
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_canvas_error(canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f->dev, &cmd));
    memset(&region, 0, sizeof(region));
    region.width = DU_W;
    region.height = DU_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &region, f->rb, 0u, DU_PITCH);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)DU_PITCH * DU_H));
}

static LnvNode du_add(DuFx_ *f, LnvNode parent, LnvWidgetClassId cls, float x, float y, float w, float h)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    if (w > 0.0f) LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    if (h > 0.0f) LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    return n;
}

/* The pixel is `c` over white. */
static void du_expect(const DuFx_ *f, int x, int y, LnvColor8 c, int line)
{
    const uint8_t *p = f->px + (size_t)y * DU_PITCH + (size_t)x * 4u;
    const int want[3] = {255 + ((int)c.r - 255) * c.a / 255, 255 + ((int)c.g - 255) * c.a / 255, 255 + ((int)c.b - 255) * c.a / 255};
    int i;
    for (i = 0; i < 3; ++i) {
        if (abs((int)p[i] - want[i]) > 2) {
            lnv_test_failf(__FILE__, line, "(%d, %d) is %d %d %d, not %d %d %d", x, y, p[0], p[1], p[2], want[0], want[1], want[2]);
            return;
        }
    }
}
#define DU_EXPECT(f, x, y, c) du_expect((f), (x), (y), (c), __LINE__)

/* 48 x 24: the left half in currentColor, the right half in a color of its own. */
static LnvDrawing *du_drawing(LnvContext *ctx, LnvColor8 own)
{
    static DwData d;
    LnvDrawing *drawing = NULL;
    LnvPaint current = lnv_paint_solid(lnv_color8(0, 0, 0, 255)), right = lnv_paint_solid(own);
    dw_init(&d, 48.0f, 24.0f);
    dw_fill_rect(&d, lnv_rect(0.0f, 0.0f, 24.0f, 24.0f), lnv_corner_radii(0.0f), &current, 1u, NULL);
    dw_fill_rect(&d, lnv_rect(24.0f, 0.0f, 24.0f, 24.0f), lnv_corner_radii(0.0f), &right, 0u, NULL);
    dw_finish(&d);
    LNV_CHECK_OK(dw_create(ctx, d.bytes, d.size, false, &drawing));
    dw_free(&d);
    return drawing;
}

static const LnvColor8 k_white = {255, 255, 255, 255}, k_own = {20, 160, 220, 255};

/* In its proportions in the middle, in the foreground color of whoever shows it. */
static void test_drawing_icon(void)
{
    const LnvColor8 red = lnv_color8(200, 30, 40, 255), faint = lnv_color8(200, 30, 40, 102);
    DuFx_ f;
    LnvDrawing *drawing;
    LnvNode icon, button, inside;
    LnvIconDesc d = lnv_icon_desc_default();
    uint64_t objects;
    LnvColor8 fg;
    if (!du_open(&f)) {
        du_close(&f);
        return;
    }
    objects = lnv_context_live_objects(f.ctx);
    drawing = du_drawing(f.ctx, k_own);
    LNV_CHECK(lnv_ui_icon_register_drawing(f.ui, "app.flag", NULL, 0u) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_ui_icon_register_drawing(f.ui, "app.flag", drawing, LNV_ICON_FLAG_STROKE) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!lnv_ui_icon_exists(f.ui, "app.flag"));
    LNV_CHECK_OK(lnv_ui_icon_register_drawing(f.ui, "app.flag", drawing, 0u));
    lnv_drawing_release(drawing);       /* the registry has it */
    LNV_CHECK(lnv_context_live_objects(f.ctx) == objects + 1u);

    icon = du_add(&f, f.page, LNV_WIDGET_ICON, 8.0f, 8.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, icon, LNV_PROP_ICON_SIZE, 48.0f));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, icon, LNV_PROP_ICON_NAME, "app.flag"));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, icon, LNV_PROP_FOREGROUND, red));
    du_frame(&f);
    DU_EXPECT(&f, 32, 14, k_white);     /* 48 x 48 at (8, 8): the drawing is from y = 20 to 44 */
    DU_EXPECT(&f, 32, 48, k_white);
    DU_EXPECT(&f, 20, 22, red);
    DU_EXPECT(&f, 20, 42, red);
    DU_EXPECT(&f, 44, 32, k_own);
    DU_EXPECT(&f, 60, 32, k_white);

    LNV_CHECK_OK(lnv_node_set_color(f.ui, icon, LNV_PROP_FOREGROUND, faint));   /* all of it is translucent */
    du_frame(&f);
    DU_EXPECT(&f, 20, 32, faint);
    DU_EXPECT(&f, 44, 32, lnv_color8(20, 160, 220, 102));

    /* All in one color, by the same name */
    drawing = du_drawing(f.ctx, lnv_color8(20, 160, 220, 128));
    LNV_CHECK_OK(lnv_ui_icon_register_drawing(f.ui, "app.flag", drawing, LNV_ICON_FLAG_RECOLOR));
    lnv_drawing_release(drawing);
    LNV_CHECK(lnv_context_live_objects(f.ctx) == objects + 1u);   /* the first one is gone */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, icon, LNV_PROP_FOREGROUND, red));
    du_frame(&f);
    DU_EXPECT(&f, 20, 32, red);
    DU_EXPECT(&f, 44, 32, lnv_color8(200, 30, 40, 128));

    /* In a button: its own foreground, and that of a disabled one */
    button = du_add(&f, f.page, LNV_WIDGET_BUTTON, 8.0f, 64.0f, 112.0f, 56.0f);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ICON, &inside));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, inside, LNV_PROP_ICON_SIZE, 48.0f));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, inside, LNV_PROP_ICON_NAME, "app.flag"));
    LNV_CHECK_OK(lnv_node_append(f.ui, button, inside));
    {
        LnvPaint plain = lnv_paint_solid(k_white);
        LnvValue v = lnv_value_brush(plain);
        LNV_CHECK_OK(lnv_node_set(f.ui, button, LNV_PROP_BACKGROUND, &v));
    }
    LNV_CHECK_OK(lnv_node_set_color(f.ui, button, LNV_PROP_FOREGROUND, lnv_color8(10, 90, 20, 255)));
    du_frame(&f);
    {
        LnvRect r = lnv_node_window_bounds(f.ui, inside);
        const int x = (int)(r.x + r.w * 0.25f), y = (int)(r.y + r.h * 0.5f);
        DU_EXPECT(&f, x, y, lnv_color8(10, 90, 20, 255));
        LNV_CHECK_OK(lnv_node_set_color(f.ui, button, LNV_PROP_FOREGROUND, lnv_color8(150, 0, 90, 255)));
        du_frame(&f);
        DU_EXPECT(&f, x, y, lnv_color8(150, 0, 90, 255));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, button, LNV_PROP_ENABLED, false));
        du_frame(&f);
        fg = lnv_w_effective_fg_(f.ui, lnv_ui_get_node_(f.ui, inside));
        LNV_CHECK(f.px[(size_t)y * DU_PITCH + (size_t)x * 4u + 1u] == f.px[(size_t)y * DU_PITCH + (size_t)(x + 2) * 4u + 1u] && fg.a > 0u);
    }

    /* Another kind of icon in its place, and back; then none */
    {
        static const uint8_t k_green[4] = {0, 255, 0, 255};
        d.kind = LNV_ICON_BITMAP;
        d.rgba8_pixels = k_green;
        d.width = d.height = 1u;
        LNV_CHECK_OK(lnv_ui_icon_register(f.ui, "app.flag", &d));
        LNV_CHECK(lnv_context_live_objects(f.ctx) == objects);
        du_frame(&f);
        DU_EXPECT(&f, 32, 14, lnv_color8(0, 255, 0, 255));
        drawing = du_drawing(f.ctx, k_own);
        d = lnv_icon_desc_default();
        d.kind = LNV_ICON_DRAWING;
        d.drawing = drawing;
        d.size = (uint32_t)offsetof(LnvIconDesc, drawing);   /* a program from before there were drawings */
        LNV_CHECK(lnv_ui_icon_register(f.ui, "app.flag", &d) == LNV_ERR_INVALID_ARGUMENT);
        d.kind = LNV_ICON_BITMAP;
        d.rgba8_pixels = k_green;
        d.width = d.height = 1u;
        LNV_CHECK_OK(lnv_ui_icon_register(f.ui, "app.flag", &d));
        LNV_CHECK_OK(lnv_ui_icon_register_drawing(f.ui, "app.flag", drawing, 0u));
        lnv_drawing_release(drawing);
        du_frame(&f);
        DU_EXPECT(&f, 32, 14, k_white);
        DU_EXPECT(&f, 44, 32, k_own);
        LNV_CHECK_OK(lnv_ui_icon_unregister(f.ui, "app.flag"));
        LNV_CHECK(lnv_context_live_objects(f.ctx) == objects);
        drawing = du_drawing(f.ctx, k_own);
        LNV_CHECK_OK(lnv_ui_icon_register_drawing(f.ui, "app.flag", drawing, 0u));   /* and with the UI */
        lnv_drawing_release(drawing);
    }
    du_close(&f);
}

typedef struct DuCanvas_ {
    LnvRender2DImage image;
} DuCanvas_;

static void du_canvas_draw(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    lnv_canvas_draw_image(canvas, ((const DuCanvas_ *)user)->image, NULL, bounds, k_white, LNV_CANVAS_SAMPLING_LINEAR);
}

/* The size of an Image, how it fits, its tint; currentColor is the foreground that it inherits. */
static void test_drawing_image(void)
{
    const LnvColor8 red = lnv_color8(200, 30, 40, 255);
    DuFx_ f;
    LnvDrawing *drawing;
    LnvNode box, picture, own;
    LnvValue v;
    LnvRect r;
    DuCanvas_ mine;
    if (!du_open(&f)) {
        du_close(&f);
        return;
    }
    drawing = du_drawing(f.ctx, k_own);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_IMAGE;
    LNV_CHECK_OK(lnv_render2d_image_from_drawing(f.r2d, drawing, &v.u.image));
    lnv_drawing_release(drawing);
    box = du_add(&f, f.page, LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 128.0f, 128.0f);
    LNV_CHECK_OK(lnv_node_set_color(f.ui, box, LNV_PROP_FOREGROUND, red));
    picture = du_add(&f, box, LNV_WIDGET_IMAGE, 4.0f, 4.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, picture, LNV_PROP_SOURCE, &v));
    mine.image = v.u.image;
    own = du_add(&f, box, LNV_WIDGET_CANVAS, 76.0f, 4.0f, 48.0f, 24.0f);
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(f.ui, own, du_canvas_draw, &mine));
    du_frame(&f);
    r = lnv_node_bounds(f.ui, picture);
    LNV_CHECK(r.w == 48.0f && r.h == 24.0f);
    DU_EXPECT(&f, 10, 10, red);
    DU_EXPECT(&f, 40, 10, k_own);
    DU_EXPECT(&f, 82, 10, lnv_color8(0, 0, 0, 255));   /* the application's own canvas: black, whatever an Image had before */
    DU_EXPECT(&f, 112, 10, k_own);

    LNV_CHECK_OK(lnv_node_set_color(f.ui, box, LNV_PROP_FOREGROUND, lnv_color8(0, 120, 60, 255)));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, picture, LNV_PROP_TINT, lnv_color8(255, 255, 255, 128)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, picture, LNV_PROP_WIDTH, lnv_length_dp(64.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, picture, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, picture, LNV_PROP_FIT, 1u));   /* cover: 128 x 64, and only the middle is seen */
    du_frame(&f);
    DU_EXPECT(&f, 6, 6, lnv_color8(0, 120, 60, 128));
    DU_EXPECT(&f, 30, 60, lnv_color8(0, 120, 60, 128));
    DU_EXPECT(&f, 42, 60, lnv_color8(20, 160, 220, 128));
    DU_EXPECT(&f, 70, 40, k_white);
    DU_EXPECT(&f, 2, 40, k_white);
    lnv_render2d_image_destroy(f.r2d, v.u.image);
    v.u.image.id = 0u;
    LNV_CHECK_OK(lnv_node_set(f.ui, picture, LNV_PROP_SOURCE, &v));
    LNV_CHECK_OK(lnv_node_detach(f.ui, own));
    du_frame(&f);
    DU_EXPECT(&f, 6, 6, k_white);
    du_close(&f);
}

LNV_TEST_SUITE(ui_drawing) = {
    {"ui.drawing.icon", test_drawing_icon},
    {"ui.drawing.image", test_drawing_image},
};
LNV_TEST_SUITE_COUNT(ui_drawing);
