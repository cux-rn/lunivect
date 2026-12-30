/*
 * See frame_scenes.h.
 * SPDX-License-Identifier: MIT
 */
#include "frame_scenes.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FP_CONTROLS (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)

LnvResult fp_result = LNV_OK;
const char *fp_where = "";

bool fp_ok(LnvResult r, const char *what)
{
    if (r != LNV_OK && fp_result == LNV_OK) {
        fp_result = r;
        fp_where = what;
    }
    return r == LNV_OK;
}

/* ==== Controls =============================================================================== */

/* In a window the UI is the same one for all scenes, and has the control since the last time. */
static void fp_control(LnvResult r, const char *what)
{
    (void)fp_ok(r == LNV_ERR_ALREADY_EXISTS ? LNV_OK : r, what);
}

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
    fp_control(lnv_ui_register_widget_glass_view(fp->ui), "GlassView");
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

    fp_control(lnv_ui_register_widget_viewport3d(fp->ui), "Viewport3D");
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
    {"table", fp_table_make, fp_scroll_step},
    {"icons", fp_icons_make, fp_scroll_step},
    {"video", fp_film_make, fp_film_step},
    {"view3d", fp_view_make, fp_view_step},
    {"home", fp_home_make, fp_scroll_step},
};

const FpScene *fp_scene(uint32_t index)
{
    return index < (uint32_t)LNV_ARRAY_COUNT(fp_scenes) ? &fp_scenes[index] : NULL;
}

/* ==== All of them ============================================================================ */

/* The page of all scenes but the gallery, which fills the root itself. */
void fp_scene_make(Fp *fp, const FpScene *s)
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

void fp_scene_destroy(Fp *fp)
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
