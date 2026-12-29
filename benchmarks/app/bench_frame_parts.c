/*
 * What one frame of an application costs, part by part (T6-RFC-05, RFC-0057): what could a separate render thread take off the UI thread?
 *
 * SPDX-License-Identifier: MIT
 *
 *   ui          the event, the changes of the application, lnv_ui_begin_frame and lnv_ui_update
 *   record      lnv_ui_draw: the controls are written into the canvas. A Viewport3D records and submits its picture in here too,
 *               which a render thread could do as well: for view3d, record + translate + submit is what it could take at most.
 *   translate   lnv_render2d_end: the canvas becomes commands of the GPU
 *   submit      lnv_gpu_submit and lnv_gpu_end_frame
 *   display     only with --window: the call that presents, and the wait for the next refresh
 *
 * Without --window the program does what lnv_app_render_ of LnvApp does, in the same order, but draws into a texture, and starts a
 * frame every 1/144 s, so that the clocks of the processors are those of an application and not those of a loop without pauses.
 * --window opens a real window (of LnvApp) for each scene; record and translate are one number there.
 *
 *   bench-frame-parts [--scene home|table|icons|video|view3d|all] [--backend d3d11|d3d12|vulkan|metal] [--software]
 *                     [--width N --height N --scale S] [--seconds S] [--stall MS] [--window] [--csv FILE]
 *                     [--picture FILE]   the last frame, as PPM
 */
#include "gallery_pages.h"
#include "render2d_internal.h"
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FP_MAX_FRAMES = 4096, FP_WARMUP = 90, FP_ROWS = 10000, FP_COLS = 6, FP_ICONS = 200, FP_FILMS = 3, FP_SEG = 48, FP_RINGS = 36 };

#define FP_CONTROLS (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)
#define FP_REFRESH_HZ 144.0
#define FP_FRAME_MS (1000.0 / FP_REFRESH_HZ)

typedef struct FpOpts {
    const char *scene, *csv, *picture;
    LnvGpuBackend backend;
    bool software, window;
    uint32_t width, height;
    float scale;
    double seconds;
    uint32_t stall_ms;
} FpOpts;

typedef struct FpRow {
    double ui, record, translate, submit, gpu, gap;   /* milliseconds; gap: since the frame before was handed over */
    uint64_t gpu_frame;
    uint32_t passes;
    double layer_mb;
    bool stalled;
} FpRow;

/* One scene and what it needs. All of it is made new for each scene. */
typedef struct Fp {
    const FpOpts *opt;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvNode page;
    float w, h;                /* in DIP */
    uint32_t frame;            /* of `step` */
    void (*step)(struct Fp *fp, float t);
    /* home */
    LnvGalleryState *gallery;
    LnvNode scroll;
    float scroll_range;
    /* table */
    LnvListModel rows;
    /* video */
    LnvNode film;
    LnvNode bar;
    LnvGpuYuvFrame films[FP_FILMS];
    /* view3d */
    LnvRender3D *r3d;
    LnvScene3D *scene3d;
    LnvR3dMesh ring;
    LnvR3dMaterial mat;
    LnvNode view;
    /* window */
    LnvApp *app;
    int64_t t_first_ns;
    int64_t t_stop_ns;
} Fp;

typedef struct FpScene {
    const char *name;
    void (*make)(Fp *fp);
    void (*step)(Fp *fp, float t);
} FpScene;

static FpRow fp_rows[FP_MAX_FRAMES];
static double fp_sorted[FP_MAX_FRAMES];
static LnvFrameStats fp_stats[FP_MAX_FRAMES];
static LnvResult fp_result = LNV_OK;
static const char *fp_where = "";

static bool fp_ok(LnvResult r, const char *what)
{
    if (r != LNV_OK && fp_result == LNV_OK) {
        fp_result = r;
        fp_where = what;
    }
    return r == LNV_OK;
}

/* ==== Controls =============================================================================== */

static LnvNode fp_node(Fp *fp, LnvNode parent, LnvWidgetClassId cls)
{
    LnvNode n = {0u};
    if (fp_ok(lnv_node_create(fp->ui, cls, &n), "a control")) (void)fp_ok(lnv_node_append(fp->ui, parent, n), "a child");
    return n;
}

static void fp_place(Fp *fp, LnvNode n, LnvRect at)
{
    (void)fp_ok(lnv_node_set_length(fp->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(at.x)), "a place");
    (void)fp_ok(lnv_node_set_length(fp->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(at.y)), "a place");
    (void)fp_ok(lnv_node_set_length(fp->ui, n, LNV_PROP_WIDTH, lnv_length_dp(at.w)), "a size");
    (void)fp_ok(lnv_node_set_length(fp->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(at.h)), "a size");
}

static void fp_fill(Fp *fp, LnvNode n, LnvPaint paint)
{
    const LnvValue v = lnv_value_brush(paint);
    (void)fp_ok(lnv_node_set(fp->ui, n, LNV_PROP_BACKGROUND, &v), "a colour");
}

static LnvNode fp_text(Fp *fp, LnvNode parent, const char *text)
{
    LnvNode n = fp_node(fp, parent, LNV_WIDGET_TEXT);
    (void)fp_ok(lnv_node_set_string(fp->ui, n, LNV_PROP_TEXT, text), "a text");
    return n;
}

/* Up and down again, always moving: a triangle wave between 0 and `range`, with `speed` DIP a second. */
static void fp_scroll(Fp *fp, float t, float range, float speed)
{
    const float at = fmodf(t * speed, 2.0f * range);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2.y = at < range ? at : 2.0f * range - at;
    (void)fp_ok(lnv_node_set(fp->ui, fp->scroll, LNV_PROP_SCROLL_OFFSET, &v), "scrolling");
}

/* ==== Scene 1: the first page of the gallery, scrolling ====================================== */

static void fp_home_make(Fp *fp)
{
    LnvGalleryOptions go;
    uint32_t i;
    memset(&go, 0, sizeof(go));
    go.include_chrome = true;
    go.show_new_window_button = true;
    go.window_title = "Lunivect Gallery";
    go.initial_page = LNV_GAL_PAGE_OVERVIEW;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    fp->gallery = (LnvGalleryState *)calloc(1u, sizeof(LnvGalleryState));
    if (fp->gallery == NULL) {
        (void)fp_ok(LNV_ERR_OUT_OF_MEMORY, "the gallery");
        return;
    }
    if (!fp_ok(lnv_gallery_init(fp->ctx, fp->ui, fp->r2d, &go, fp->gallery), "the gallery")) return;
    fp->scroll = fp->gallery->content_host;
    for (i = 0u; i < 30u; ++i) {   /* enough of it to scroll in a large window */
        const LnvNode card = fp_node(fp, fp->gallery->active_page_node, LNV_WIDGET_PANEL);
        const LnvNode row = fp_node(fp, card, LNV_WIDGET_ROW);
        LnvNode n;
        char text[64];
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = lnv_thickness_all(10.0f);
        (void)fp_ok(lnv_node_set(fp->ui, card, LNV_PROP_PADDING, &v), "a card");
        (void)fp_ok(lnv_node_set_float(fp->ui, row, LNV_PROP_GAP, 10.0f), "a card");
        (void)snprintf(text, sizeof(text), "Item %02u of the list, with a bar and a button", (unsigned)i + 1u);
        n = fp_text(fp, row, text);
        (void)fp_ok(lnv_node_set_length(fp->ui, n, LNV_PROP_WIDTH, lnv_length(1.0f, LNV_UNIT_FILL)), "a card");
        n = fp_node(fp, row, LNV_WIDGET_PROGRESS_BAR);
        (void)fp_ok(lnv_node_set_length(fp->ui, n, LNV_PROP_WIDTH, lnv_length_dp(140.0f)), "a card");
        (void)fp_ok(lnv_node_set_float(fp->ui, n, LNV_PROP_VALUE, (float)(i * 17u % 100u)), "a card");
        n = fp_node(fp, row, LNV_WIDGET_BUTTON);
        (void)fp_ok(lnv_node_set_string(fp->ui, n, LNV_PROP_TEXT, "Open"), "a card");
    }
    fp->scroll_range = 900.0f;
}

static void fp_scroll_step(Fp *fp, float t)
{
    fp_scroll(fp, t, fp->scroll_range, 1500.0f);
}

/* ==== Scene 2: a table of 10,000 rows, scrolling ============================================= */

static uint32_t fp_table_count(const LnvListModel *m)
{
    LNV_UNUSED(m);
    return FP_ROWS;
}

static const LnvListModelVtbl fp_table_vtbl = {(uint32_t)sizeof(LnvListModelVtbl), fp_table_count, NULL, NULL, NULL, NULL, NULL};

static LnvResult fp_cell_make(LnvUi *ui, uint32_t column, void *user, LnvNode *out)
{
    LNV_UNUSED(column);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}

static void fp_cell_bind(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t column, void *user)
{
    char text[48];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    if (column == 1u) (void)snprintf(text, sizeof(text), "Order %05u", (unsigned)row);
    else (void)snprintf(text, sizeof(text), "%u.%02u", (unsigned)(row * 7919u * column % 9973u), (unsigned)(row * column % 100u));
    (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, text);
}

static void fp_table_make(Fp *fp)
{
    static const char *const titles[FP_COLS] = {"Name", "Price", "Amount", "Tax", "Weight", "Total"};
    LnvTableColumnDesc cols[FP_COLS];
    LnvTableCellDelegate cells = lnv_table_cell_delegate_default();
    uint32_t i;
    fp->scroll = fp_node(fp, fp->page, LNV_WIDGET_TABLE_VIEW);
    fp_place(fp, fp->scroll, lnv_rect(0.0f, 0.0f, fp->w, fp->h));
    (void)fp_ok(lnv_node_set_float(fp->ui, fp->scroll, LNV_PROP_ROW_HEIGHT, 28.0f), "the table");
    for (i = 0u; i < (uint32_t)FP_COLS; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = titles[i];
        cols[i].width_dip = floorf(fp->w / (float)FP_COLS) - 4.0f;
    }
    cells.create_cell = fp_cell_make;
    cells.bind_cell = fp_cell_bind;
    fp->rows.vtbl = &fp_table_vtbl;
    (void)fp_ok(lnv_table_view_set_columns(fp->ui, fp->scroll, cols, FP_COLS), "the columns");
    (void)fp_ok(lnv_table_view_set_delegate(fp->ui, fp->scroll, &cells), "the cells");
    (void)fp_ok(lnv_table_view_set_model(fp->ui, fp->scroll, &fp->rows), "the rows");
    fp->scroll_range = 28.0f * (float)FP_ROWS - fp->h;
}

/* ==== Scene 3: 200 icons that scroll below a bar of glass ==================================== */

static void fp_icons_make(Fp *fp)
{
    static const char *const names[] = {"close", "plus", "minus", "check", "search", "info", "warning", "error", "settings", "grid", "maximize", "restore"};
    const uint32_t across = 20u;
    const float cell = fp->w / (float)across, range = 200.0f, tall = (fp->h - range) / (float)(FP_ICONS / across);   /* all of them are always seen */
    LnvNode sheet, glass, row;
    uint32_t i;
    fp->scroll = fp_node(fp, fp->page, LNV_WIDGET_SCROLL_VIEW);
    fp_place(fp, fp->scroll, lnv_rect(0.0f, 0.0f, fp->w, fp->h));
    sheet = fp_node(fp, fp->scroll, LNV_WIDGET_ABSOLUTE);
    (void)fp_ok(lnv_node_set_length(fp->ui, sheet, LNV_PROP_HEIGHT, lnv_length_dp(fp->h + range)), "the sheet");
    fp_fill(fp, sheet, lnv_paint_solid(lnv_color8(28u, 60u, 120u, 255u)));
    for (i = 0u; i < (uint32_t)FP_ICONS; ++i) {
        const LnvNode n = fp_node(fp, sheet, LNV_WIDGET_ICON);
        const LnvValue white = lnv_value_color(lnv_color8(255u, 255u, 255u, 255u));
        fp_place(fp, n, lnv_rect(cell * ((float)(i % across) + 0.3f), range + tall * (float)(i / across), 24.0f, 24.0f));
        (void)fp_ok(lnv_node_set_string(fp->ui, n, LNV_PROP_ICON_NAME, names[i % LNV_ARRAY_COUNT(names)]), "an icon");
        (void)fp_ok(lnv_node_set_float(fp->ui, n, LNV_PROP_ICON_SIZE, 24.0f), "an icon");
        (void)fp_ok(lnv_node_set(fp->ui, n, LNV_PROP_FOREGROUND, &white), "an icon");
    }
    (void)fp_ok(lnv_ui_register_widget_glass_view(fp->ui), "GlassView");
    glass = fp_node(fp, fp->page, LNV_WIDGET_GLASS_VIEW);
    fp_place(fp, glass, lnv_rect(fp->w * 0.5f - 260.0f, 24.0f, 520.0f, 56.0f));
    row = fp_node(fp, glass, LNV_WIDGET_ROW);
    for (i = 0u; i < 5u; ++i) {
        const LnvNode n = fp_node(fp, row, LNV_WIDGET_BUTTON);
        (void)fp_ok(lnv_node_set_string(fp->ui, n, LNV_PROP_TEXT, "Action"), "a button");
    }
    fp->scroll_range = range;
}

/* ==== Scene 4: a film of 1920x1080 with controls above it ==================================== */

static void fp_film_make(Fp *fp)
{
    enum { W = 1920, H = 1080 };
    uint8_t *luma = (uint8_t *)malloc((size_t)W * H), *chroma = (uint8_t *)malloc((size_t)W * H / 2u);
    LnvNode bar, row;
    uint32_t i, x, y;
    if (luma == NULL || chroma == NULL) (void)fp_ok(LNV_ERR_OUT_OF_MEMORY, "the film");
    for (i = 0u; i < (uint32_t)FP_FILMS && fp_result == LNV_OK; ++i) {   /* the pictures of a decoder that keeps them in textures */
        LnvGpuTextureDesc td;
        LnvGpuTextureData data;
        LnvGpuYuvFrame *f = &fp->films[i];
        for (y = 0u; y < (uint32_t)H; ++y) {
            for (x = 0u; x < (uint32_t)W; ++x) luma[y * W + x] = (uint8_t)(32u + ((x + y + 40u * i) / 8u) % 180u);
        }
        for (y = 0u; y < (uint32_t)H / 2u; ++y) {
            for (x = 0u; x < (uint32_t)W; ++x) chroma[y * W + x] = (uint8_t)(x % 2u == 0u ? 90u + x / 24u : 90u + y / 8u);
        }
        memset(f, 0, sizeof(*f));
        f->size = (uint32_t)sizeof(*f);
        f->plane_count = 2u;
        f->layout = LNV_YUV_LAYOUT_NV12;
        f->color_space.matrix = LNV_COLOR_MATRIX_BT709;
        f->color_space.range = LNV_COLOR_RANGE_LIMITED;
        f->primaries = LNV_COLOR_PRIMARIES_BT709;
        f->width = f->src_width = W;
        f->height = f->src_height = H;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        td.width = W;
        td.height = H;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED;
        td.debug_name = "bench.film";
        data.data = luma;
        data.row_pitch = W;
        (void)fp_ok(lnv_gpu_texture_create(fp->dev, &td, &data, &f->planes[0]), "the film");
        td.format = LNV_GPU_FORMAT_RG8_UNORM;
        td.width = W / 2u;
        td.height = H / 2u;
        data.data = chroma;
        (void)fp_ok(lnv_gpu_texture_create(fp->dev, &td, &data, &f->planes[1]), "the film");
    }
    free(luma);
    free(chroma);
    fp->film = fp_node(fp, fp->page, LNV_WIDGET_VIDEO_VIEW);
    fp_place(fp, fp->film, lnv_rect(0.0f, 0.0f, fp->w, fp->h));
    bar = fp_node(fp, fp->page, LNV_WIDGET_PANEL);
    fp_place(fp, bar, lnv_rect(40.0f, fp->h - 130.0f, fp->w - 80.0f, 100.0f));
    fp_fill(fp, bar, lnv_paint_solid(lnv_color8(20u, 20u, 24u, 170u)));
    row = fp_node(fp, bar, LNV_WIDGET_ROW);
    (void)fp_ok(lnv_node_set_float(fp->ui, row, LNV_PROP_GAP, 12.0f), "the controls of the film");
    for (i = 0u; i < 5u; ++i) {
        const LnvNode n = fp_node(fp, row, LNV_WIDGET_BUTTON);
        (void)fp_ok(lnv_node_set_string(fp->ui, n, LNV_PROP_TEXT, "Chapter"), "the controls of the film");
    }
    fp->bar = fp_node(fp, row, LNV_WIDGET_SLIDER);
    (void)fp_ok(lnv_node_set_length(fp->ui, fp->bar, LNV_PROP_WIDTH, lnv_length(1.0f, LNV_UNIT_FILL)), "the controls of the film");
    (void)fp_text(fp, row, "00:41 / 03:20");
}

static void fp_film_step(Fp *fp, float t)
{
    (void)fp_ok(lnv_video_view_set_frame(fp->ui, fp->film, &fp->films[(uint32_t)(t * 60.0f) % (uint32_t)FP_FILMS], 1920u, 1080u), "a picture of the film");
    (void)fp_ok(lnv_node_set_float(fp->ui, fp->bar, LNV_PROP_VALUE, fmodf(t * 5.0f, 100.0f)), "the controls of the film");
}

/* ==== Scene 5: a Viewport3D with a camera that goes round ==================================== */

static void fp_ring(Fp *fp)
{
    static LnvVec3 pos[(FP_SEG + 1) * (FP_SEG + 1)], nrm[(FP_SEG + 1) * (FP_SEG + 1)];
    static uint16_t idx[FP_SEG * FP_SEG * 6];
    LnvR3dMeshDesc d = lnv_r3d_mesh_desc_init();
    uint32_t i, k, n = 0u;
    for (i = 0u; i <= (uint32_t)FP_SEG; ++i) {
        const float a = 6.2831853f * (float)i / (float)FP_SEG;
        for (k = 0u; k <= (uint32_t)FP_SEG; ++k) {
            const float t = 6.2831853f * (float)k / (float)FP_SEG;
            nrm[n] = lnv_vec3(cosf(t) * sinf(a), sinf(t), cosf(t) * cosf(a));
            pos[n] = lnv_vec3(sinf(a) + 0.4f * nrm[n].x, 0.4f * nrm[n].y, cosf(a) + 0.4f * nrm[n].z);
            ++n;
        }
    }
    for (i = 0u, n = 0u; i < (uint32_t)FP_SEG; ++i) {
        for (k = 0u; k < (uint32_t)FP_SEG; ++k) {
            const uint32_t p = i * ((uint32_t)FP_SEG + 1u) + k, q = p + (uint32_t)FP_SEG + 1u;
            idx[n++] = (uint16_t)p; idx[n++] = (uint16_t)q; idx[n++] = (uint16_t)(q + 1u);
            idx[n++] = (uint16_t)p; idx[n++] = (uint16_t)(q + 1u); idx[n++] = (uint16_t)(p + 1u);
        }
    }
    d.positions = pos;
    d.normals = nrm;
    d.vertex_count = (uint32_t)LNV_ARRAY_COUNT(pos);
    d.index_format = LNV_R3D_INDEX_UINT16;
    d.indices = idx;
    d.index_count = n;
    (void)fp_ok(lnv_r3d_mesh_create(fp->r3d, &d, &fp->ring), "the ring");
}

static void fp_view_make(Fp *fp)
{
    const LnvS3dNode none = {0u};
    LnvR3dMaterialDesc m = lnv_r3d_material_desc_init();
    LnvViewport3DConfig cfg = lnv_viewport3d_config_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvS3dNode lamp = {0u};
    LnvNode side;
    uint32_t i;
    if (!fp_ok(lnv_r3d_create(fp->dev, NULL, &fp->r3d), "Render3D")) return;
    fp_ring(fp);
    m.base_color_factor.r = 0.8f;
    m.base_color_factor.g = 0.3f;
    m.base_color_factor.b = 0.1f;
    m.roughness_factor = 0.4f;
    (void)fp_ok(lnv_r3d_material_create(fp->r3d, &m, &fp->mat), "the material");
    if (!fp_ok(lnv_s3d_create(fp->r3d, NULL, &fp->scene3d), "the scene")) return;
    for (i = 0u; i < (uint32_t)FP_RINGS; ++i) {
        LnvS3dTransform at = lnv_s3d_transform_init();
        LnvS3dNode n = {0u};
        at.translation = lnv_vec3(3.2f * ((float)(i % 6u) - 2.5f), 0.5f * (float)(i % 3u), 3.2f * ((float)(i / 6u) - 2.5f));
        (void)fp_ok(lnv_s3d_node_create(fp->scene3d, none, "ring", &n), "the scene");
        (void)fp_ok(lnv_s3d_node_set_trs(fp->scene3d, n, &at), "the scene");
        (void)fp_ok(lnv_s3d_node_set_mesh(fp->scene3d, n, fp->ring, &fp->mat, 1u), "the scene");
    }
    sun.direction = lnv_vec3(-0.48f, -0.8f, -0.36f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    (void)fp_ok(lnv_s3d_node_create(fp->scene3d, none, "sun", &lamp), "the sun");
    (void)fp_ok(lnv_s3d_node_set_light(fp->scene3d, lamp, &sun), "the sun");

    if (!fp_ok(lnv_ui_register_widget_viewport3d(fp->ui), "Viewport3D")) return;
    fp->view = fp_node(fp, fp->page, LNV_WIDGET_VIEWPORT3D);
    fp_place(fp, fp->view, lnv_rect(260.0f, 0.0f, fp->w - 260.0f, fp->h));
    side = fp_node(fp, fp->page, LNV_WIDGET_COLUMN);
    fp_place(fp, side, lnv_rect(0.0f, 0.0f, 250.0f, fp->h));
    for (i = 0u; i < 16u; ++i) (void)fp_text(fp, side, "A part of the model");
    cfg.shadows.cascade_count = 1u;
    (void)fp_ok(lnv_viewport3d_set_config(fp->ui, fp->view, &cfg), "the view");
    (void)fp_ok(lnv_viewport3d_bind(fp->ui, fp->view, fp->scene3d, none), "the view");
}

static void fp_view_step(Fp *fp, float t)
{
    LnvViewport3DOrbit o;
    memset(&o, 0, sizeof(o));
    o.distance = 21.0f;
    o.yaw_rad = 0.8f * t;
    o.pitch_rad = 0.6f;
    (void)fp_ok(lnv_viewport3d_set_orbit(fp->ui, fp->view, &o, false), "the camera");
}

static const FpScene fp_scenes[] = {
    {"home", fp_home_make, fp_scroll_step},
    {"table", fp_table_make, fp_scroll_step},
    {"icons", fp_icons_make, fp_scroll_step},
    {"video", fp_film_make, fp_film_step},
    {"view3d", fp_view_make, fp_view_step},
};

/* ==== What both ways share =================================================================== */

/* The page of all scenes but the gallery, which fills the root itself. */
static void fp_scene_make(Fp *fp, const FpScene *s)
{
    fp->step = s->step;
    if (s->make != fp_home_make) {
        if (!fp_ok(lnv_ui_register_builtin_widgets(fp->ui, FP_CONTROLS), "the controls")) return;
        fp->page = fp_node(fp, lnv_ui_root(fp->ui), LNV_WIDGET_ABSOLUTE);
        fp_place(fp, fp->page, lnv_rect(0.0f, 0.0f, fp->w, fp->h));
        fp_fill(fp, fp->page, lnv_paint_solid(lnv_color8(250u, 250u, 252u, 255u)));
    }
    if (fp_result == LNV_OK) s->make(fp);
}

/* After the UI; before the device. */
static void fp_scene_destroy(Fp *fp)
{
    uint32_t i;
    lnv_s3d_destroy(fp->scene3d);
    if (fp->r3d != NULL) {
        lnv_r3d_material_destroy(fp->r3d, fp->mat);
        lnv_r3d_mesh_destroy(fp->r3d, fp->ring);
        lnv_r3d_destroy(fp->r3d);
    }
    for (i = 0u; i < (uint32_t)FP_FILMS; ++i) {
        lnv_gpu_texture_destroy(fp->dev, fp->films[i].planes[0]);
        lnv_gpu_texture_destroy(fp->dev, fp->films[i].planes[1]);
    }
}

static int fp_compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

typedef double (*FpPart)(const FpRow *row);
static double fp_ui(const FpRow *r) { return r->ui; }
static double fp_record(const FpRow *r) { return r->record; }
static double fp_translate(const FpRow *r) { return r->translate; }
static double fp_submit(const FpRow *r) { return r->submit; }
static double fp_rest(const FpRow *r) { return r->translate + r->submit; }
static double fp_most(const FpRow *r) { return r->record + r->translate + r->submit; }
static double fp_all(const FpRow *r) { return r->ui + r->record + r->translate + r->submit; }
static double fp_gpu(const FpRow *r) { return r->gpu; }
static double fp_layers(const FpRow *r) { return r->layer_mb; }
static double fp_passes(const FpRow *r) { return (double)r->passes; }

/* Sort the values of the frames without a stall. Returns how many there are. */
static uint32_t fp_sort(uint32_t n, FpPart part)
{
    uint32_t i, count = 0u;
    for (i = 0u; i < n; ++i) {
        if (!fp_rows[i].stalled && part(&fp_rows[i]) >= 0.0) fp_sorted[count++] = part(&fp_rows[i]);
    }
    qsort(fp_sorted, count, sizeof(double), fp_compare);
    return count;
}

static double fp_at(uint32_t count, double p)
{
    uint32_t i;
    if (count == 0u) return -1.0;
    i = (uint32_t)(p * (double)(count - 1u) + 0.5);
    return fp_sorted[i];
}

static void fp_print(const char *name, uint32_t n, FpPart part, const char *unit)
{
    const uint32_t count = fp_sort(n, part);
    printf("  %-22s P50 %8.3f  P95 %8.3f  P99 %8.3f  max %8.3f %s\n", name, fp_at(count, 0.5), fp_at(count, 0.95), fp_at(count, 0.99), fp_at(count, 1.0), unit);
}

/* ==== Without a window ======================================================================= */

static LnvFontCollection *fp_fonts(LnvTextEngine *te)
{
    LnvFontCollection *fc = NULL;
#if defined(LNV_BENCH_FONT_PATH)
    LnvFontSource src;
    LnvFontCollectionDesc d;
    memset(&src, 0, sizeof(src));
    memset(&d, 0, sizeof(d));
    src.path = LNV_BENCH_FONT_PATH;
    d.size = (uint32_t)sizeof(d);
    d.sources = &src;
    d.source_count = 1u;
    d.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    (void)fp_ok(lnv_font_collection_create(te, &d, &fc), "the font");
#else
    LNV_UNUSED(te);
#endif
    return fc;
}

/* How many targets the frame drew into, and the memory of the temporary textures it used. */
static void fp_targets(const Fp *fp, FpRow *row)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    const uint64_t now = lnv_gpu_current_frame(fp->dev);
    double bytes = 0.0;
    uint32_t i;
    lnv_render2d_stats(fp->r2d, &st);
    row->passes = 1u + st.layers + st.filter_passes;
    for (i = 0u; i < fp->r2d->layer_pool_count; ++i) {
        const LnvR2dLayerTex_ *t = &fp->r2d->layer_pool[i];
        const double px = (double)t->width * (double)t->height;
        if (t->last_used_frame != now) continue;
        bytes += px * (t->format == LNV_GPU_FORMAT_R8_UNORM ? 1.0 : (t->format == LNV_GPU_FORMAT_RGBA16_FLOAT ? 8.0 : 4.0));
    }
    row->layer_mb = bytes / (1024.0 * 1024.0);
}

static void fp_times_of_gpu(LnvGpuDevice *dev, uint32_t n, uint32_t *next)
{
    while (*next < n) {
        FpRow *row = &fp_rows[*next];
        LnvGpuFrameTiming ft;
        LnvResult r;
        memset(&ft, 0, sizeof(ft));
        if (row->gpu_frame == 0u) break;
        r = lnv_gpu_frame_timing(dev, row->gpu_frame, &ft, NULL, 0u);
        if (r == LNV_ERR_BUSY) break;
        row->gpu = r == LNV_OK ? (double)ft.gpu_ns * 1e-6 : -1.0;
        ++*next;
    }
}

static void fp_report(const char *scene, uint32_t n, uint32_t stall_ms)
{
    double worst = 0.0;
    uint32_t i, late = 0u, saved = 0u, stalls = 0u, held = 0u;
    printf("%s: %u frames\n", scene, (unsigned)n);
    fp_print("ui", n, fp_ui, "ms");
    fp_print("record", n, fp_record, "ms");
    fp_print("translate", n, fp_translate, "ms");
    fp_print("submit", n, fp_submit, "ms");
    fp_print("translate + submit", n, fp_rest, "ms");
    fp_print("  + record", n, fp_most, "ms");
    fp_print("all of the CPU", n, fp_all, "ms");
    fp_print("GPU", n, fp_gpu, "ms");
    fp_print("layer textures", n, fp_layers, "MB");
    fp_print("render targets", n, fp_passes, "");
    for (i = 0u; i < n; ++i) {
        const FpRow *r = &fp_rows[i];
        if (r->stalled) {
            ++stalls;
            worst = fmax(worst, r->gap);
            continue;
        }
        if (fp_all(r) <= FP_FRAME_MS) continue;
        ++late;
        if (fmax(r->ui + r->record, fp_rest(r)) <= FP_FRAME_MS) ++saved;
        if (r->ui + r->record > FP_FRAME_MS) ++held;
    }
    printf("  longer than %.2f ms: %u frames, of which a thread for translate + submit saves %u; ui + record are too long in %u\n",
           FP_FRAME_MS, (unsigned)late, (unsigned)saved, (unsigned)held);
    if (stalls != 0u) printf("  stall of %u ms, %u times: no new picture for up to %.1f ms\n", (unsigned)stall_ms, (unsigned)stalls, worst);
}

static bool fp_csv(const char *path, const char *scene, uint32_t n, bool append)
{
    FILE *f = fopen(path, append ? "ab" : "wb");
    uint32_t i;
    if (f == NULL) return false;
    if (!append) fprintf(f, "scene,frame,ui_ms,record_ms,translate_ms,submit_ms,gpu_ms,gap_ms,targets,layer_mb,stalled\n");
    for (i = 0u; i < n; ++i) {
        const FpRow *r = &fp_rows[i];
        fprintf(f, "%s,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%u,%.3f,%u\n", scene, (unsigned)i, r->ui, r->record, r->translate, r->submit, r->gpu, r->gap,
                (unsigned)r->passes, r->layer_mb, r->stalled ? 1u : 0u);
    }
    return fclose(f) == 0;
}

/* What the last frame looks like, to see that it is what is meant to be measured. */
static bool fp_picture(const Fp *fp, LnvGpuTexture rt)
{
    const uint32_t w = fp->opt->width, h = fp->opt->height, pitch = (w * 4u + 255u) & ~255u;
    LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
    LnvGpuTextureRegion all;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuBuffer rb = {0u};
    uint8_t *px = (uint8_t *)malloc((size_t)pitch * h);
    FILE *out = NULL;
    bool ok;
    uint32_t x, y;
    memset(&all, 0, sizeof(all));
    all.width = w;
    all.height = h;
    bd.byte_size = (uint64_t)pitch * h;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    ok = px != NULL && lnv_gpu_buffer_create(fp->dev, &bd, NULL, &rb) == LNV_OK && lnv_gpu_begin_frame(fp->dev, NULL) == LNV_OK;
    if (ok && lnv_gpu_acquire_command_buffer(fp->dev, &cmd) == LNV_OK) {
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &all, rb, 0u, pitch);
        ok = lnv_gpu_submit(fp->dev, cmd) == LNV_OK;
    }
    if (ok) {
        ok = lnv_gpu_end_frame(fp->dev) == LNV_OK && lnv_gpu_wait_idle(fp->dev) == LNV_OK &&
             lnv_gpu_buffer_read(fp->dev, rb, 0u, px, (uint64_t)pitch * h) == LNV_OK;
    }
    if (ok) out = fopen(fp->opt->picture, "wb");
    if (out != NULL) {
        fprintf(out, "P6\n%u %u\n255\n", (unsigned)w, (unsigned)h);
        for (y = 0u; y < h; ++y) {
            for (x = 0u; x < w; ++x) (void)fwrite(px + (size_t)y * pitch + (size_t)x * 4u, 1u, 3u, out);
        }
        fclose(out);
    }
    lnv_gpu_buffer_destroy(fp->dev, rb);
    free(px);
    return out != NULL;
}

static void fp_offscreen(Fp *fp, const FpScene *s, bool append)
{
    const FpOpts *opt = fp->opt;
    const int64_t period = (int64_t)(1e9 / FP_REFRESH_HZ);
    const uint32_t frames = (uint32_t)(opt->seconds * FP_REFRESH_HZ);   /* fp_args: at most FP_MAX_FRAMES */
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvGpuTexture rt = {0u};
    int64_t start, before = 0;
    uint32_t f, next = 0u;
    bool timing = false;
    dd.backend = opt->backend;
    dd.flags = opt->software ? LNV_GPU_DEVICE_SOFTWARE : 0u;
    if (!fp_ok(lnv_gpu_device_create(fp->ctx, &dd, &fp->dev), "the GPU device")) return;
    if (fp_ok(lnv_gpu_device_caps(fp->dev, &caps), "the GPU device") && caps.timestamp_queries) timing = lnv_gpu_set_timing(fp->dev, true) == LNV_OK;
    if (!append) printf("%s, %s, %ux%u at %.2f, a frame every %.2f ms\n", caps.device_name, lnv_gpu_backend_name(opt->backend),
                        (unsigned)opt->width, (unsigned)opt->height, (double)opt->scale, FP_FRAME_MS);
    if (fp_ok(lnv_render2d_create(fp->dev, NULL, &fp->r2d), "Render2D") && fp_ok(lnv_text_engine_create(fp->ctx, NULL, &te), "Text")) {
        LnvGpuTextureDesc td;
        fc = fp_fonts(te);
        ud.render2d = fp->r2d;
        ud.text = te;
        ud.fonts = fc;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = opt->width;
        td.height = opt->height;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        td.debug_name = "bench.frame";
        if (fp_ok(lnv_gpu_texture_create(fp->dev, &td, NULL, &rt), "the target") && fp_ok(lnv_ui_create(fp->ctx, &ud, &fp->ui), "the UI")) {
            if (fc != NULL) (void)fp_ok(lnv_node_set_string(fp->ui, lnv_ui_root(fp->ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"), "the font");
            fp_scene_make(fp, s);
        }
    }
    memset(fp_rows, 0, sizeof(fp_rows));
    start = lnv_time_now_ns();
    for (f = 0u; f < (uint32_t)FP_WARMUP + frames && fp_result == LNV_OK; ++f) {
        const bool measured = f >= (uint32_t)FP_WARMUP;
        const bool stall = measured && opt->stall_ms != 0u && f % 72u == 36u;
        FpRow *row = &fp_rows[measured ? f - (uint32_t)FP_WARMUP : 0u];
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvGpuFrameInfo info;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvCanvas *canvas = NULL;
        LnvRender2DTarget t;
        LnvEvent ev;
        int64_t now = lnv_time_now_ns(), t0, tu, t1, t2, t3;
        if (start > now) lnv_sleep_ns(start - now);   /* the refresh that LnvApp waits for */
        else start = now;
        start += period;
        memset(&info, 0, sizeof(info));
        if (!fp_ok(lnv_gpu_begin_frame(fp->dev, &info), "a frame")) break;
        t0 = lnv_time_now_ns();
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t0;
        ev.u.pointer.x = fp->w * 0.5f + (float)(f % 8u);
        ev.u.pointer.y = fp->h * 0.5f;
        (void)lnv_ui_push_event(fp->ui, &ev);
        fp->step(fp, (float)f / (float)FP_REFRESH_HZ);
        if (stall) lnv_sleep_ns((int64_t)opt->stall_ms * LNV_NS_PER_MS);   /* what an application does that reads a file in a click handler */
        fi.width = fp->w;
        fi.height = fp->h;
        fi.content_scale = opt->scale;
        fi.time_ns = t0;
        (void)fp_ok(lnv_ui_begin_frame(fp->ui, &fi), "the UI");
        (void)fp_ok(lnv_ui_update(fp->ui), "the UI");
        tu = lnv_time_now_ns();
        (void)fp_ok(lnv_gpu_acquire_command_buffer(fp->dev, &cmd), "a command buffer");
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = lnv_color8(245u, 247u, 250u, 255u);
        t.content_scale = opt->scale;
        t.time_ns = t0;
        if (!fp_ok(lnv_render2d_begin(fp->r2d, &t, &canvas), "the canvas")) break;
        (void)fp_ok(lnv_ui_draw(fp->ui, canvas), "drawing the UI");
        t1 = lnv_time_now_ns();
        (void)fp_ok(lnv_render2d_end(fp->r2d, canvas, cmd), "the canvas");
        t2 = lnv_time_now_ns();
        (void)fp_ok(lnv_gpu_submit(fp->dev, cmd), "submitting");
        if (measured) fp_targets(fp, row);
        (void)fp_ok(lnv_gpu_end_frame(fp->dev), "the end of the frame");
        t3 = lnv_time_now_ns();
        row->ui = (double)(tu - t0) * 1e-6;
        row->record = (double)(t1 - tu) * 1e-6;
        row->translate = (double)(t2 - t1) * 1e-6;
        row->submit = (double)(t3 - t2) * 1e-6;
        row->gap = before != 0 ? (double)(t3 - before) * 1e-6 : 0.0;
        row->gpu = -1.0;
        row->gpu_frame = timing ? info.frame : 0u;
        row->stalled = stall;
        before = t3;
        if (measured) fp_times_of_gpu(fp->dev, f - (uint32_t)FP_WARMUP, &next);
    }
    if (fp_result == LNV_OK) fp_report(s->name, frames, opt->stall_ms);
    if (fp_result == LNV_OK && opt->csv != NULL && !fp_csv(opt->csv, s->name, frames, append)) (void)fp_ok(LNV_ERR_IO, "the CSV file");
    if (fp_result == LNV_OK && opt->picture != NULL && !fp_picture(fp, rt)) (void)fp_ok(LNV_ERR_IO, "the picture");
    lnv_ui_destroy(fp->ui);
    fp_scene_destroy(fp);
    lnv_gpu_texture_destroy(fp->dev, rt);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(fp->r2d);
    lnv_gpu_device_destroy(fp->dev);
}

/* ==== With a window ========================================================================== */

/* Runs in lnv_ui_update, and asks for the next one: the same steps as without a window. */
static void fp_window_step(LnvUi *ui, void *user)
{
    Fp *fp = (Fp *)user;
    const int64_t now = lnv_time_now_ns();
    if (fp->t_first_ns == 0) {
        fp->t_first_ns = now;
        fp->t_stop_ns = now + (int64_t)((fp->opt->seconds + 1.0) * 1e9);
    }
    if (now >= fp->t_stop_ns || fp_result != LNV_OK) {
        lnv_app_quit(fp->app);
        return;
    }
    fp->step(fp, (float)((double)(now - fp->t_first_ns) * 1e-9));
    if (fp->opt->stall_ms != 0u && ++fp->frame % 72u == 0u) lnv_sleep_ns((int64_t)fp->opt->stall_ms * LNV_NS_PER_MS);
    (void)fp_ok(lnv_ui_post(ui, fp_window_step, fp), "the next step");
}

static double fp_from(const LnvFrameStats *a, uint32_t k)
{
    int64_t ns;
    if (k == 0u) ns = a->t_record_begin_ns - a->t_wait_end_ns;
    else if (k == 1u) ns = a->t_record_end_ns - a->t_record_begin_ns;
    else if (k == 2u) ns = a->t_submit_end_ns - a->t_record_end_ns;
    else ns = a->t_present_end_ns - a->t_submit_end_ns;
    return (double)ns * 1e-6;
}

/* The parts of frame `i` (1 or more) with a window: input and update, record, submit, present; the wait, and the time since the last picture. */
static double fp_window_part(uint32_t i, uint32_t k)
{
    const LnvFrameStats *a = &fp_stats[i], *last = &fp_stats[i - 1u];
    return k < 4u ? fp_from(a, k) : (double)((k == 4u ? a->t_wait_end_ns : a->t_present_end_ns) - last->t_present_end_ns) * 1e-6;
}

static bool fp_window_csv(const char *path, const char *scene, uint32_t skip, uint32_t n, bool append)
{
    FILE *f = fopen(path, append ? "ab" : "wb");
    uint32_t i, k;
    if (f == NULL) return false;
    if (!append) fprintf(f, "scene,frame,update_ms,record_ms,submit_ms,present_ms,wait_ms,gap_ms\n");
    for (i = skip + 1u; i < n; ++i) {
        fprintf(f, "%s,%u", scene, (unsigned)(i - skip - 1u));
        for (k = 0u; k < 6u; ++k) fprintf(f, ",%.4f", fp_window_part(i, k));
        fprintf(f, "\n");
    }
    return fclose(f) == 0;
}

static void fp_window_report(const Fp *fp, const char *scene, bool append)
{
    static const char *const names[6] = {"input + update", "record (ui, translate)", "submit", "present", "wait for the display", "from picture to picture"};
    const uint32_t n = lnv_app_frame_stats(fp->app, fp_stats, (uint32_t)FP_MAX_FRAMES), skip = n < 60u ? n : 60u;
    uint32_t i, k;
    printf("%s, in a window: %u frames\n", scene, (unsigned)(n - skip));
    for (k = 0u; k < 6u; ++k) {
        uint32_t count = 0u;
        for (i = skip + 1u; i < n; ++i) fp_sorted[count++] = fp_window_part(i, k);
        qsort(fp_sorted, count, sizeof(double), fp_compare);
        printf("  %-24s P50 %8.3f  P95 %8.3f  P99 %8.3f  max %8.3f ms\n", names[k], fp_at(count, 0.5), fp_at(count, 0.95), fp_at(count, 0.99), fp_at(count, 1.0));
    }
    if (fp->opt->csv != NULL && !fp_window_csv(fp->opt->csv, scene, skip, n, append)) (void)fp_ok(LNV_ERR_IO, "the CSV file");
}

static void fp_window(Fp *fp, const FpScene *s, bool append)
{
    const FpOpts *opt = fp->opt;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *win = NULL;
    dd.backend = opt->backend;
    ad.app_name = "Lunivect bench-frame-parts";
    ad.gpu = &dd;
    ad.frame_stats_capacity = FP_MAX_FRAMES;
    if (!fp_ok(lnv_app_create(fp->ctx, &ad, &fp->app), "the app")) return;
    wd.title = "bench-frame-parts";
    wd.width = (int32_t)fp->w;
    wd.height = (int32_t)fp->h;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    wd.present_mode = LNV_GPU_PRESENT_FIFO;
    wd.ui = true;
    if (fp_ok(lnv_window_create(fp->app, &wd, &win), "the window")) {
        fp->ui = lnv_window_ui(win);
        fp->dev = lnv_app_device(fp->app);
        fp->r2d = lnv_app_render2d(fp->app);
        fp_scene_make(fp, s);
        (void)fp_ok(lnv_ui_post(fp->ui, fp_window_step, fp), "the first step");
        if (fp_result == LNV_OK) (void)fp_ok(lnv_app_run(fp->app), "the app");
        if (fp_result == LNV_OK) fp_window_report(fp, s->name, append);
        lnv_window_destroy(win);
    }
    fp_scene_destroy(fp);
    lnv_app_destroy(fp->app);
}

/* ==== Command line =========================================================================== */

static int fp_usage(void)
{
    fprintf(stderr, "usage: bench-frame-parts [--scene home|table|icons|video|view3d|all] [--backend d3d11|d3d12|vulkan|metal] [--software]\n"
                    "                         [--width N --height N --scale S] [--seconds S] [--stall MS] [--window] [--csv FILE] [--picture FILE]\n");
    return 2;
}

static bool fp_args(int argc, char **argv, FpOpts *o)
{
    int i;
    for (i = 1; i < argc; ++i) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(a, "--software") == 0) { o->software = true; continue; }
        if (strcmp(a, "--window") == 0) { o->window = true; continue; }
        if (v == NULL) return false;
        ++i;
        if (strcmp(a, "--scene") == 0) o->scene = v;
        else if (strcmp(a, "--csv") == 0) o->csv = v;
        else if (strcmp(a, "--picture") == 0) o->picture = v;
        else if (strcmp(a, "--width") == 0) o->width = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--height") == 0) o->height = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--scale") == 0) o->scale = (float)strtod(v, NULL);
        else if (strcmp(a, "--seconds") == 0) o->seconds = strtod(v, NULL);
        else if (strcmp(a, "--stall") == 0) o->stall_ms = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--backend") == 0) {
            if (strcmp(v, "d3d11") == 0) o->backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(v, "d3d12") == 0) o->backend = LNV_GPU_BACKEND_D3D12;
            else if (strcmp(v, "vulkan") == 0) o->backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(v, "metal") == 0) o->backend = LNV_GPU_BACKEND_METAL;
            else return false;
        } else return false;
    }
    return o->width >= 640u && o->width <= 7680u && o->height >= 480u && o->height <= 4320u && o->scale >= 0.5f && o->scale <= 4.0f &&
           o->seconds > 0.0 && o->seconds <= 20.0 && o->stall_ms <= 1000u;
}

int main(int argc, char **argv)
{
    static Fp fp;
    FpOpts opt;
    uint32_t i, ran = 0u;
    memset(&opt, 0, sizeof(opt));
    opt.scene = "all";
#if defined(_WIN32)
    opt.backend = LNV_GPU_BACKEND_D3D11;
#elif defined(__APPLE__)
    opt.backend = LNV_GPU_BACKEND_METAL;
#else
    opt.backend = LNV_GPU_BACKEND_VULKAN;
#endif
    opt.width = 2560u;
    opt.height = 1440u;
    opt.scale = 1.5f;
    opt.seconds = 6.0;
    if (!fp_args(argc, argv, &opt)) return fp_usage();
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(fp_scenes) && fp_result == LNV_OK; ++i) {
        const FpScene *s = &fp_scenes[i];
        if (strcmp(opt.scene, "all") != 0 && strcmp(opt.scene, s->name) != 0) continue;
        memset(&fp, 0, sizeof(fp));
        fp.opt = &opt;
        fp.w = (float)opt.width / opt.scale;
        fp.h = (float)opt.height / opt.scale;
        if (!fp_ok(lnv_context_create(NULL, &fp.ctx), "the context")) break;
        if (opt.window) fp_window(&fp, s, ran != 0u);
        else fp_offscreen(&fp, s, ran != 0u);
        if (fp_result != LNV_OK) fprintf(stderr, "bench-frame-parts: %s: %s: %s (%s)\n", s->name, fp_where, lnv_result_name(fp_result), lnv_context_last_error(fp.ctx));
        lnv_context_destroy(fp.ctx);
        free(fp.gallery);
        ++ran;
    }
    if (ran == 0u) return fp_usage();
    return fp_result == LNV_OK ? 0 : 1;
}
