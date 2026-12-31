/*
 * Lunivect Gallery v1 - shared UI shell and showcase page builders (T2-GAL-01).
 * SPDX-License-Identifier: MIT
 */
#include "gallery_pages.h"

#include "gallery_icons.h"
#include "gallery_pictures.h"

#include "lunivect/core/color_ops.h"
#if defined(LNV_HAS_VIEWPORT3D)
#  include "lunivect/ext/viewport3d.h"
#endif
#include "lunivect/ui_machine.h"
#include "lunivect/ui_pickers.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct GalPageInfo {
    LnvGalleryPageId id;
    const char *slug;
    const char *title;
    const char *nav_label;
    const char *icon_name;
} GalPageInfo;

static const GalPageInfo g_gal_pages[LNV_GAL_PAGE_COUNT] = {
    {LNV_GAL_PAGE_OVERVIEW, "overview", "Overview & Layout Containers", "Overview", "grid"},
    {LNV_GAL_PAGE_BUTTONS, "buttons", "Buttons, Text & Icons", "Buttons & Text", "buttons"},
    {LNV_GAL_PAGE_SELECTION, "selection", "CheckBox, RadioButton & Switch", "Selection", "selection"},
    {LNV_GAL_PAGE_RANGE, "range", "Slider & ProgressBar", "Slider & Progress", "sliders"},
    {LNV_GAL_PAGE_INPUT, "input", "TextField, Tooltip & Dates", "Input & Tooltip", "input"},
    {LNV_GAL_PAGE_MEDIA, "media", "Image & Canvas", "Image & Canvas", "image"},
    {LNV_GAL_PAGE_TEXT, "text", "Text Multi-Script Showcase", "Multi-Script Text", "type"},
    {LNV_GAL_PAGE_DPI_THEME, "dpi_theme", "DPI, Density & Themes", "DPI & Themes", "palette"},
    {LNV_GAL_PAGE_EXTENDED, "extended", "ListView & SplitView", "List & Split", "list"},
    {LNV_GAL_PAGE_OVERLAYS_TABS, "overlays", "TabView, Menu & Dialog", "Tabs & Overlays", "layers"},
    {LNV_GAL_PAGE_PRO_WIDGETS, "pro_widgets", "IDE Pro Widgets & Inspector", "Pro Widgets", "code"},
    {LNV_GAL_PAGE_WORKBENCH, "workbench", "Workbench & Document Tabs", "Workbench", "settings"},
    {LNV_GAL_PAGE_MOTION, "motion", "Enter, Exit, Move & Shared Element", "Motion", "layers"},
    {LNV_GAL_PAGE_COLOR, "color", "Colors Beyond sRGB & HDR", "Wide Color", "palette"},
    {LNV_GAL_PAGE_SVG, "svg", "SVG Icons & Pictures", "SVG", "image"},
    {LNV_GAL_PAGE_3D, "3d", "A 3D Scene in the UI", "3D", "layers"},
};

const char *lnv_gallery_page_slug(LnvGalleryPageId id)
{
    if ((unsigned)id >= (unsigned)LNV_GAL_PAGE_COUNT) return "overview";
    return g_gal_pages[id].slug;
}

const char *lnv_gallery_page_title(LnvGalleryPageId id)
{
    if ((unsigned)id >= (unsigned)LNV_GAL_PAGE_COUNT) return "Overview";
    return g_gal_pages[id].title;
}

bool lnv_gallery_parse_page(const char *slug, LnvGalleryPageId *out_id)
{
    unsigned i;
    if (slug == NULL || out_id == NULL) return false;
    for (i = 0u; i < (unsigned)LNV_GAL_PAGE_COUNT; ++i) {
        if (strcmp(slug, g_gal_pages[i].slug) == 0) {
            *out_id = g_gal_pages[i].id;
            return true;
        }
    }
    return false;
}

/* ==== Small UI Helper Functions ============================================================== */

static void gal_set_padding(LnvUi *ui, LnvNode node, float l, float t, float r, float b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(l, t, r, b);
    (void)lnv_node_set(ui, node, LNV_PROP_PADDING, &v);
}

static void gal_set_bg(LnvUi *ui, LnvNode node, LnvColor8 c)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(c);
    (void)lnv_node_set(ui, node, LNV_PROP_BACKGROUND, &v);
}

static void gal_set_border(LnvUi *ui, LnvNode node, LnvColor8 c, float thickness, float radius)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(c);
    (void)lnv_node_set(ui, node, LNV_PROP_BORDER_BRUSH, &v);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(thickness);
    (void)lnv_node_set(ui, node, LNV_PROP_BORDER_THICKNESS, &v);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(radius);
    (void)lnv_node_set(ui, node, LNV_PROP_CORNER_RADIUS, &v);
}

static LnvNode gal_make_text(LnvUi *ui, const char *str, float size)
{
    LnvNode t = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK) {
        (void)lnv_node_set_string(ui, t, LNV_PROP_TEXT, str);
        if (size > 0.0f) (void)lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, size);
    }
    return t;
}

static LnvNode gal_make_card(LnvUi *ui, const char *heading, LnvNode *out_body)
{
    LnvNode panel = {0u}, col = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &panel) != LNV_OK) return panel;
    gal_set_padding(ui, panel, 10.0f, 8.0f, 10.0f, 8.0f);
    gal_set_border(ui, panel, lnv_color8(148u, 163u, 184u, 96u), 1.0f, 6.0f);

    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK) {
        (void)lnv_node_set_float(ui, col, LNV_PROP_GAP, 6.0f);
        if (heading != NULL && heading[0] != '\0') {
            LnvNode h = gal_make_text(ui, heading, 13.0f);
            (void)lnv_node_set_int(ui, h, LNV_PROP_FONT_WEIGHT, 600);
            (void)lnv_node_append(ui, col, h);
        }
        (void)lnv_node_append(ui, panel, col);
    }
    if (out_body != NULL) *out_body = col;
    return panel;
}

static LnvNode gal_make_swatch(LnvUi *ui, const char *label, LnvColor8 bg, float w, float h)
{
    LnvNode p = {0u}, t;
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &p) != LNV_OK) return p;
    if (w > 0.0f) (void)lnv_node_set_length(ui, p, LNV_PROP_WIDTH, lnv_length_dp(w));
    if (h > 0.0f) (void)lnv_node_set_length(ui, p, LNV_PROP_HEIGHT, lnv_length_dp(h));
    gal_set_bg(ui, p, bg);
    gal_set_border(ui, p, lnv_color8(15u, 23u, 42u, 48u), 1.0f, 4.0f);
    gal_set_padding(ui, p, 6.0f, 4.0f, 6.0f, 4.0f);
    t = gal_make_text(ui, label, 11.0f);
    (void)lnv_node_set_color(ui, t, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u));
    (void)lnv_node_append(ui, p, t);
    return p;
}

/* ==== Canvas Custom Draw Callbacks =========================================================== */

static void gal_canvas_draw_chart(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    LnvPaint bg = lnv_paint_solid(lnv_color8(15u, 23u, 42u, 255u));
    LnvPaint grid = lnv_paint_solid(lnv_color8(51u, 65u, 85u, 255u));
    LnvPaint line_p = lnv_paint_solid(lnv_color8(56u, 189u, 248u, 255u));
    LnvPaint accent = lnv_paint_solid(lnv_color8(244u, 63u, 94u, 255u));
    LnvStroke st_grid, st_wave;
    int i;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);

    lnv_canvas_fill_rect(canvas, bounds, &bg);

    memset(&st_grid, 0, sizeof(st_grid));
    st_grid.width = 1.0f;
    for (i = 1; i < 4; ++i) {
        float y = bounds.y + bounds.h * ((float)i / 4.0f);
        lnv_canvas_stroke_line(canvas, lnv_vec2(bounds.x, y), lnv_vec2(bounds.x + bounds.w, y), &st_grid, &grid);
    }

    memset(&st_wave, 0, sizeof(st_wave));
    st_wave.width = 2.0f;
    st_wave.cap = LNV_STROKE_CAP_ROUND;
    for (i = 0; i < 16; ++i) {
        float t0 = (float)i / 16.0f;
        float t1 = (float)(i + 1) / 16.0f;
        float x0 = bounds.x + 8.0f + t0 * (bounds.w - 16.0f);
        float x1 = bounds.x + 8.0f + t1 * (bounds.w - 16.0f);
        float y0 = bounds.y + bounds.h * (0.5f - 0.34f * sinf(t0 * 6.2831853f * 1.5f));
        float y1 = bounds.y + bounds.h * (0.5f - 0.34f * sinf(t1 * 6.2831853f * 1.5f));
        lnv_canvas_stroke_line(canvas, lnv_vec2(x0, y0), lnv_vec2(x1, y1), &st_wave, &line_p);
    }

    /* Deliberately extend outside bounds to demonstrate Canvas default clip=true. */
    lnv_canvas_fill_ellipse(canvas, lnv_rect(bounds.x + bounds.w - 14.0f, bounds.y - 10.0f, 32.0f, 32.0f), &accent);
}

static void gal_canvas_draw_dpi_grid(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    LnvPaint bg = lnv_paint_solid(lnv_color8(241u, 245u, 249u, 255u));
    LnvPaint line_p = lnv_paint_solid(lnv_color8(37u, 99u, 235u, 255u));
    LnvPaint bar_p = lnv_paint_solid(lnv_color8(15u, 23u, 42u, 255u));
    LnvStroke st;
    float x;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);

    lnv_canvas_fill_rect(canvas, bounds, &bg);
    memset(&st, 0, sizeof(st));
    st.width = 1.0f;
    for (x = 8.0f; x < bounds.w; x += 16.0f) {
        lnv_canvas_stroke_line(canvas, lnv_vec2(bounds.x + x, bounds.y + 4.0f),
                               lnv_vec2(bounds.x + x, bounds.y + bounds.h - 4.0f), &st, &line_p);
    }
    lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x + 8.0f, bounds.y + bounds.h * 0.5f - 1.0f, bounds.w - 16.0f, 2.0f),
                         &bar_p);
}

/* ==== Interactive Handlers =================================================================== */

static void gal_on_nav_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    unsigned i;
    LNV_UNUSED(ui);
    if (st == NULL || ev == NULL) return;
    for (i = 0u; i < (unsigned)LNV_GAL_PAGE_COUNT; ++i) {
        if (ev->current.id == st->nav_buttons[i].id) {
            (void)lnv_gallery_select_page(st, (LnvGalleryPageId)i);
            return;
        }
    }
}

static void gal_on_theme_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    unsigned i;
    LNV_UNUSED(ui);
    if (st == NULL || ev == NULL) return;
    for (i = 0u; i < 3u; ++i) {
        if (ev->current.id == st->theme_buttons[i].id) {
            (void)lnv_gallery_apply_theme(st, (LnvBuiltinTheme)i, st->current_density);
            return;
        }
    }
}

static void gal_on_density_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    unsigned i;
    LNV_UNUSED(ui);
    if (st == NULL || ev == NULL) return;
    for (i = 0u; i < 3u; ++i) {
        if (ev->current.id == st->density_buttons[i].id) {
            (void)lnv_gallery_apply_theme(st, st->current_theme, (LnvDensity)i);
            return;
        }
    }
}

static void gal_on_new_window_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (st != NULL && st->opts.on_new_window != NULL) {
        st->opts.on_new_window(st->opts.callback_user);
    }
}

static void gal_on_range_slider_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    LnvValue v;
    char buf[48];
    LNV_UNUSED(ev);
    if (st == NULL || st->range_slider.id == 0u) return;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, st->range_slider, LNV_PROP_VALUE, &v) == LNV_OK && v.type == LNV_VALUE_FLOAT) {
        if (st->range_progress.id != 0u) {
            (void)lnv_node_set_float(ui, st->range_progress, LNV_PROP_VALUE, v.u.f);
        }
        if (st->range_readout.id != 0u) {
            (void)snprintf(buf, sizeof(buf), "Linked value: %.0f%%", (double)v.u.f);
            (void)lnv_node_set_string(ui, st->range_readout, LNV_PROP_TEXT, buf);
        }
    }
}

/* ==== Page Builders ========================================================================== */

static void gal_build_overview_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, row = {0u}, grid = {0u}, stack = {0u}, abs_box = {0u}, dock = {0u};

    (void)lnv_node_append(ui, page,
                          gal_make_text(ui, "Phase 2 layout containers: Row, Column, Grid, Stack, Absolute, Dock, ScrollView, Panel.",
                                        12.0f));

    /* Row + Grid card */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "Row & Grid", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
        (void)lnv_node_append(ui, row, gal_make_swatch(ui, "Row A", lnv_color8(37u, 99u, 235u, 255u), 76.0f, 28.0f));
        (void)lnv_node_append(ui, row, gal_make_swatch(ui, "Row B", lnv_color8(16u, 185u, 129u, 255u), 76.0f, 28.0f));
        (void)lnv_node_append(ui, row, gal_make_swatch(ui, "Row C", lnv_color8(245u, 158u, 11u, 255u), 76.0f, 28.0f));
        (void)lnv_node_append(ui, c_body, row);
    }
    if (lnv_node_create(ui, LNV_WIDGET_GRID, &grid) == LNV_OK) {
        LnvGridTrack cols[3] = {
            {lnv_length_fill(1.0f), 0.0f, INFINITY, NULL},
            {lnv_length_fill(1.0f), 0.0f, INFINITY, NULL},
            {lnv_length_fill(1.0f), 0.0f, INFINITY, NULL},
        };
        LnvGridTrack rows[2] = {
            {lnv_length_dp(26.0f), 0.0f, INFINITY, NULL},
            {lnv_length_dp(26.0f), 0.0f, INFINITY, NULL},
        };
        LnvValue tv;
        memset(&tv, 0, sizeof(tv));
        tv.type = LNV_VALUE_TRACKS;
        tv.u.tracks.items = cols;
        tv.u.tracks.count = 3u;
        (void)lnv_node_set(ui, grid, LNV_PROP_COLUMNS, &tv);
        tv.u.tracks.items = rows;
        tv.u.tracks.count = 2u;
        (void)lnv_node_set(ui, grid, LNV_PROP_ROWS, &tv);
        (void)lnv_node_set_float(ui, grid, LNV_PROP_COLUMN_GAP, 6.0f);
        (void)lnv_node_set_float(ui, grid, LNV_PROP_ROW_GAP, 6.0f);
        (void)lnv_node_set_length(ui, grid, LNV_PROP_WIDTH, lnv_length_dp(380.0f));
        {
            LnvNode g0 = gal_make_swatch(ui, "0,0 (span 2)", lnv_color8(79u, 70u, 229u, 255u), 0.0f, 26.0f);
            LnvNode g1 = gal_make_swatch(ui, "0,2", lnv_color8(236u, 72u, 153u, 255u), 0.0f, 26.0f);
            LnvNode g2 = gal_make_swatch(ui, "1,0", lnv_color8(14u, 165u, 233u, 255u), 0.0f, 26.0f);
            LnvNode g3 = gal_make_swatch(ui, "1,1..2", lnv_color8(20u, 184u, 166u, 255u), 0.0f, 26.0f);
            (void)lnv_node_append(ui, grid, g0);
            (void)lnv_node_append(ui, grid, g1);
            (void)lnv_node_append(ui, grid, g2);
            (void)lnv_node_append(ui, grid, g3);
            (void)lnv_node_set_int(ui, g0, LNV_PROP_GRID_ROW, 0);
            (void)lnv_node_set_int(ui, g0, LNV_PROP_GRID_COLUMN, 0);
            (void)lnv_node_set_int(ui, g0, LNV_PROP_GRID_COLUMN_SPAN, 2);
            (void)lnv_node_set_int(ui, g1, LNV_PROP_GRID_ROW, 0);
            (void)lnv_node_set_int(ui, g1, LNV_PROP_GRID_COLUMN, 2);
            (void)lnv_node_set_int(ui, g2, LNV_PROP_GRID_ROW, 1);
            (void)lnv_node_set_int(ui, g2, LNV_PROP_GRID_COLUMN, 0);
            (void)lnv_node_set_int(ui, g3, LNV_PROP_GRID_ROW, 1);
            (void)lnv_node_set_int(ui, g3, LNV_PROP_GRID_COLUMN, 1);
            (void)lnv_node_set_int(ui, g3, LNV_PROP_GRID_COLUMN_SPAN, 2);
        }
        (void)lnv_node_append(ui, c_body, grid);
    }

    /* Stack, Absolute & Dock side-by-side */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "Stack, Absolute & Dock", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f);
        if (lnv_node_create(ui, LNV_WIDGET_STACK, &stack) == LNV_OK) {
            LnvNode back = gal_make_swatch(ui, "Stack Base", lnv_color8(51u, 65u, 85u, 255u), 110.0f, 64.0f);
            LnvNode top = gal_make_swatch(ui, "Badge", lnv_color8(220u, 38u, 38u, 255u), 56.0f, 24.0f);
            (void)lnv_node_set_enum(ui, top, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_END);
            (void)lnv_node_set_enum(ui, top, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_END);
            (void)lnv_node_append(ui, stack, back);
            (void)lnv_node_append(ui, stack, top);
            (void)lnv_node_append(ui, row, stack);
        }
        if (lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_box) == LNV_OK) {
            LnvNode a1 = gal_make_swatch(ui, "Abs(6,6)", lnv_color8(37u, 99u, 235u, 255u), 70.0f, 24.0f);
            LnvNode a2 = gal_make_swatch(ui, "Abs(38,34)", lnv_color8(16u, 185u, 129u, 255u), 76.0f, 24.0f);
            (void)lnv_node_set_length(ui, abs_box, LNV_PROP_WIDTH, lnv_length_dp(120.0f));
            (void)lnv_node_set_length(ui, abs_box, LNV_PROP_HEIGHT, lnv_length_dp(64.0f));
            (void)lnv_node_append(ui, abs_box, a1);
            (void)lnv_node_append(ui, abs_box, a2);
            (void)lnv_node_set_length(ui, a1, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(6.0f));
            (void)lnv_node_set_length(ui, a1, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(6.0f));
            (void)lnv_node_set_length(ui, a2, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(38.0f));
            (void)lnv_node_set_length(ui, a2, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(34.0f));
            (void)lnv_node_append(ui, row, abs_box);
        }
        if (lnv_node_create(ui, LNV_WIDGET_DOCK, &dock) == LNV_OK) {
            LnvNode dtop = gal_make_swatch(ui, "Top", lnv_color8(79u, 70u, 229u, 255u), 0.0f, 24.0f);
            LnvNode dleft = gal_make_swatch(ui, "L", lnv_color8(245u, 158u, 11u, 255u), 30.0f, 0.0f);
            LnvNode dfill = gal_make_swatch(ui, "Fill", lnv_color8(14u, 165u, 233u, 255u), 0.0f, 0.0f);
            (void)lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(130.0f));
            (void)lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(64.0f));
            (void)lnv_node_append(ui, dock, dtop);
            (void)lnv_node_append(ui, dock, dleft);
            (void)lnv_node_append(ui, dock, dfill);
            (void)lnv_node_set_enum(ui, dtop, LNV_PROP_DOCK_SIDE, 1u);  /* top */
            (void)lnv_node_set_enum(ui, dleft, LNV_PROP_DOCK_SIDE, 0u); /* left */
            (void)lnv_node_set_enum(ui, dfill, LNV_PROP_DOCK_SIDE, 4u); /* fill */
            (void)lnv_node_append(ui, row, dock);
        }
        (void)lnv_node_append(ui, c_body, row);
    }
}

static void gal_build_buttons_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, r1 = {0u}, r2 = {0u}, r3 = {0u};
    static const char *const vnames[4] = {"Primary", "Secondary", "Ghost", "Danger"};
    static const char *const icons[8] = {"check", "close", "minimize", "maximize", "chevron-down", "search", "info", "plus"};
    int i;

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Button Variants (Normal & Disabled)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &r1) == LNV_OK) {
        (void)lnv_node_set_float(ui, r1, LNV_PROP_GAP, 8.0f);
        for (i = 0; i < 4; ++i) {
            LnvNode b;
            if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                (void)lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, (uint32_t)i);
                (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, vnames[i]);
                (void)lnv_node_append(ui, r1, b);
            }
        }
        (void)lnv_node_append(ui, c_body, r1);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &r2) == LNV_OK) {
        (void)lnv_node_set_float(ui, r2, LNV_PROP_GAP, 8.0f);
        for (i = 0; i < 4; ++i) {
            LnvNode b;
            if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                (void)lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, (uint32_t)i);
                (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, vnames[i]);
                (void)lnv_node_set_bool(ui, b, LNV_PROP_ENABLED, false);
                (void)lnv_node_append(ui, r2, b);
            }
        }
        (void)lnv_node_append(ui, c_body, r2);
    }

    /* Button with Icon + Text child */
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &r3) == LNV_OK) {
        LnvNode b = {0u}, inner = {0u}, ico = {0u};
        (void)lnv_node_set_float(ui, r3, LNV_PROP_GAP, 10.0f);
        if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
            (void)lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, 0u);
            if (lnv_node_create(ui, LNV_WIDGET_ROW, &inner) == LNV_OK) {
                (void)lnv_node_set_float(ui, inner, LNV_PROP_GAP, 6.0f);
                (void)lnv_node_set_enum(ui, inner, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
                if (lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK) {
                    (void)lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, "check");
                    (void)lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 14.0f);
                    (void)lnv_node_append(ui, inner, ico);
                }
                (void)lnv_node_append(ui, inner, gal_make_text(ui, "Confirm Action", 13.0f));
                (void)lnv_node_append(ui, b, inner);
            }
            (void)lnv_node_append(ui, r3, b);
        }
        (void)lnv_node_append(ui, c_body, r3);
    }

    /* Built-in Icon gallery */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "Built-in Vector Icons & Typography", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &r1) == LNV_OK) {
        (void)lnv_node_set_float(ui, r1, LNV_PROP_GAP, 12.0f);
        for (i = 0; i < 8; ++i) {
            LnvNode ico = {0u};
            if (lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK) {
                (void)lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, icons[i]);
                (void)lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 18.0f);
                (void)lnv_node_append(ui, r1, ico);
            }
        }
        (void)lnv_node_append(ui, c_body, r1);
    }
    {
        LnvNode ell = gal_make_text(ui, "Ellipsis truncation demo: this single-line label exceeds its box width.", 12.0f);
        (void)lnv_node_set_length(ui, ell, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
        (void)lnv_node_set_int(ui, ell, LNV_PROP_MAX_LINES, 1);
        (void)lnv_node_set_enum(ui, ell, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
        (void)lnv_node_append(ui, c_body, ell);
    }
}

static void gal_build_selection_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, row = {0u};

    /* CheckBox states */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "CheckBox (Unchecked / Checked / Indeterminate / Disabled)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        LnvNode cb1 = {0u}, cb2 = {0u}, cb3 = {0u}, cb4 = {0u};
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 14.0f);
        if (lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb1) == LNV_OK) {
            (void)lnv_node_set_string(ui, cb1, LNV_PROP_TEXT, "Unchecked");
            (void)lnv_node_append(ui, row, cb1);
        }
        if (lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb2) == LNV_OK) {
            (void)lnv_node_set_string(ui, cb2, LNV_PROP_TEXT, "Checked");
            (void)lnv_node_set_bool(ui, cb2, LNV_PROP_CHECKED, true);
            (void)lnv_node_append(ui, row, cb2);
        }
        if (lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb3) == LNV_OK) {
            (void)lnv_node_set_string(ui, cb3, LNV_PROP_TEXT, "Mixed");
            (void)lnv_node_set_bool(ui, cb3, LNV_PROP_INDETERMINATE, true);
            (void)lnv_node_append(ui, row, cb3);
        }
        if (lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb4) == LNV_OK) {
            (void)lnv_node_set_string(ui, cb4, LNV_PROP_TEXT, "Disabled");
            (void)lnv_node_set_bool(ui, cb4, LNV_PROP_CHECKED, true);
            (void)lnv_node_set_bool(ui, cb4, LNV_PROP_ENABLED, false);
            (void)lnv_node_append(ui, row, cb4);
        }
        (void)lnv_node_append(ui, c_body, row);
    }

    /* RadioButton group */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "RadioButton Group", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        static const char *const opts[4] = {"Vulkan", "D3D11", "Metal", "Disabled"};
        int i;
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 14.0f);
        for (i = 0; i < 4; ++i) {
            LnvNode rb = {0u};
            if (lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb) == LNV_OK) {
                (void)lnv_node_set_string(ui, rb, LNV_PROP_GROUP_NAME, "gal-backend");
                (void)lnv_node_set_string(ui, rb, LNV_PROP_TEXT, opts[i]);
                if (i == 0) (void)lnv_node_set_bool(ui, rb, LNV_PROP_CHECKED, true);
                if (i == 3) (void)lnv_node_set_bool(ui, rb, LNV_PROP_ENABLED, false);
                (void)lnv_node_append(ui, row, rb);
            }
        }
        (void)lnv_node_append(ui, c_body, row);
    }

    /* Switch */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "Switch (Off / On / Disabled)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        LnvNode s1 = {0u}, s2 = {0u}, s3 = {0u};
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 16.0f);
        if (lnv_node_create(ui, LNV_WIDGET_SWITCH, &s1) == LNV_OK) {
            (void)lnv_node_set_string(ui, s1, LNV_PROP_TEXT, "VSync Off");
            (void)lnv_node_append(ui, row, s1);
        }
        if (lnv_node_create(ui, LNV_WIDGET_SWITCH, &s2) == LNV_OK) {
            (void)lnv_node_set_string(ui, s2, LNV_PROP_TEXT, "Auto DPI On");
            (void)lnv_node_set_bool(ui, s2, LNV_PROP_CHECKED, true);
            (void)lnv_node_append(ui, row, s2);
        }
        if (lnv_node_create(ui, LNV_WIDGET_SWITCH, &s3) == LNV_OK) {
            (void)lnv_node_set_string(ui, s3, LNV_PROP_TEXT, "Disabled");
            (void)lnv_node_set_bool(ui, s3, LNV_PROP_CHECKED, true);
            (void)lnv_node_set_bool(ui, s3, LNV_PROP_ENABLED, false);
            (void)lnv_node_append(ui, row, s3);
        }
        (void)lnv_node_append(ui, c_body, row);
    }
}

static void gal_build_range_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, row = {0u}, sl = {0u}, sl_dis = {0u}, sl_v = {0u};
    LnvNode pb1 = {0u}, pb2 = {0u}, pb3 = {0u};

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Slider (Interactive, Disabled & Vertical)", &c_body));
    st->range_readout = gal_make_text(ui, "Linked value: 64%", 12.0f);
    (void)lnv_node_set_string(ui, st->range_readout, LNV_PROP_FONT_FAMILY, "monospace");
    (void)lnv_node_set_enum(ui, st->range_readout, LNV_PROP_DIRECTION, 1u); /* LTR numeric readout */
    (void)lnv_node_append(ui, c_body, st->range_readout);

    if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl) == LNV_OK) {
        (void)lnv_node_set_length(ui, sl, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_string(ui, sl, LNV_PROP_ACCESSIBLE_NAME, "Linked value");
        (void)lnv_node_set_float(ui, sl, LNV_PROP_MIN, 0.0f);
        (void)lnv_node_set_float(ui, sl, LNV_PROP_MAX, 100.0f);
        (void)lnv_node_set_float(ui, sl, LNV_PROP_STEP, 1.0f);
        (void)lnv_node_set_float(ui, sl, LNV_PROP_VALUE, 64.0f);
        (void)lnv_node_on(ui, sl, LNV_UI_EVENT_CHANGE, 0u, gal_on_range_slider_change, st, NULL);
        (void)lnv_node_append(ui, c_body, sl);
        st->range_slider = sl;
    }
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 16.0f);
        if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl_dis) == LNV_OK) {
            (void)lnv_node_set_length(ui, sl_dis, LNV_PROP_WIDTH, lnv_length_dp(240.0f));
            (void)lnv_node_set_string(ui, sl_dis, LNV_PROP_ACCESSIBLE_NAME, "Disabled slider");
            (void)lnv_node_set_float(ui, sl_dis, LNV_PROP_VALUE, 35.0f);
            (void)lnv_node_set_bool(ui, sl_dis, LNV_PROP_ENABLED, false);
            (void)lnv_node_append(ui, row, sl_dis);
        }
        if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl_v) == LNV_OK) {
            (void)lnv_node_set_enum(ui, sl_v, LNV_PROP_ORIENTATION, 1u); /* vertical */
            (void)lnv_node_set_string(ui, sl_v, LNV_PROP_ACCESSIBLE_NAME, "Vertical slider");
            (void)lnv_node_set_length(ui, sl_v, LNV_PROP_HEIGHT, lnv_length_dp(72.0f));
            (void)lnv_node_set_float(ui, sl_v, LNV_PROP_VALUE, 70.0f);
            (void)lnv_node_append(ui, row, sl_v);
        }
        (void)lnv_node_append(ui, c_body, row);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "ProgressBar (Linked / 100% / Indeterminate)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb1) == LNV_OK) {
        (void)lnv_node_set_length(ui, pb1, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_float(ui, pb1, LNV_PROP_VALUE, 64.0f);
        (void)lnv_node_set_string(ui, pb1, LNV_PROP_ACCESSIBLE_NAME, "Linked value as a bar");
        (void)lnv_node_append(ui, c_body, pb1);
        st->range_progress = pb1;
    }
    if (lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb2) == LNV_OK) {
        (void)lnv_node_set_length(ui, pb2, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_float(ui, pb2, LNV_PROP_VALUE, 100.0f);
        (void)lnv_node_set_string(ui, pb2, LNV_PROP_ACCESSIBLE_NAME, "All done");
        (void)lnv_node_append(ui, c_body, pb2);
    }
    if (lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb3) == LNV_OK) {
        (void)lnv_node_set_length(ui, pb3, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_bool(ui, pb3, LNV_PROP_INDETERMINATE, true);
        (void)lnv_node_set_string(ui, pb3, LNV_PROP_ACCESSIBLE_NAME, "Busy");
        (void)lnv_node_append(ui, c_body, pb3);
    }
}

/* What an editor offers for a drawing: two buttons that open the panel, the panel itself, and the fonts. */
static void gal_build_colors_and_fonts(LnvUi *ui, LnvNode page)
{
    static const LnvColor8 swatches[6] = {
        {15u, 23u, 42u, 255u}, {239u, 68u, 68u, 255u}, {234u, 179u, 8u, 255u}, {34u, 197u, 94u, 255u}, {59u, 130u, 246u, 255u}, {168u, 85u, 247u, 128u},
    };
    LnvNode c_body = {0u}, row = {0u}, n = {0u};
    uint32_t i;
    (void)lnv_node_append(ui, page, gal_make_card(ui, "ColorWell, ColorPicker & FontPicker", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
        for (i = 0u; i < 2u; ++i) {
            if (lnv_node_create(ui, LNV_WIDGET_COLOR_WELL, &n) != LNV_OK) break;
            (void)lnv_node_set_bool(ui, n, LNV_PROP_SHOW_ALPHA, i == 1u);
            (void)lnv_node_set_string(ui, n, LNV_PROP_ACCESSIBLE_NAME, i == 0u ? "Line color" : "Fill color");
            (void)lnv_node_set_color(ui, n, LNV_PROP_COLOR, i == 0u ? swatches[1] : swatches[5]);
            (void)lnv_color_picker_set_swatches(ui, n, swatches, 6u);
            (void)lnv_node_append(ui, row, n);
        }
        if (lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &n) == LNV_OK) {
            (void)lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(220.0f));
            (void)lnv_node_set_string(ui, n, LNV_PROP_PLACEHOLDER, "Font");
            (void)lnv_node_append(ui, row, n);
        }
        (void)lnv_node_append(ui, c_body, row);
    }
    if (lnv_node_create(ui, LNV_WIDGET_COLOR_PICKER, &n) == LNV_OK) {
        (void)lnv_node_set_bool(ui, n, LNV_PROP_SHOW_ALPHA, true);
        (void)lnv_node_set_color(ui, n, LNV_PROP_COLOR, swatches[4]);
        (void)lnv_color_picker_set_swatches(ui, n, swatches, 6u);
        (void)lnv_node_set_enum(ui, n, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START);
        (void)lnv_node_append(ui, c_body, n);
    }
}

static void gal_build_input_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, tf = {0u}, row = {0u}, tt = {0u}, cal = {0u};

    (void)lnv_node_append(ui, page, gal_make_card(ui, "TextField States (Normal / Placeholder / Password / Invalid / ReadOnly / Disabled)", &c_body));

    if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
        (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Editable text with IME & Undo");
        (void)lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "Text to edit");
        (void)lnv_node_set_string(ui, tf, LNV_PROP_TOOL_TIP, "Supports grapheme editing, clipboard, undo/redo, and inline IME.");
        (void)lnv_node_append(ui, c_body, tf);
        st->input_primary_tf = tf;
    }
    if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
        (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_string(ui, tf, LNV_PROP_PLACEHOLDER, "Placeholder hint (maxLength = 32)...");
        (void)lnv_node_set_int(ui, tf, LNV_PROP_MAX_LENGTH, 32);
        (void)lnv_node_append(ui, c_body, tf);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
            (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(176.0f));
            (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "hunter2");
            (void)lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "Password");
            (void)lnv_node_set_bool(ui, tf, LNV_PROP_PASSWORD, true);
            (void)lnv_node_append(ui, row, tf);
        }
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
            (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(176.0f));
            (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Invalid value");
            (void)lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "A field with a mistake");
            (void)lnv_node_set_state(ui, tf, LNV_STATE_INVALID, true);
            (void)lnv_node_append(ui, row, tf);
        }
        (void)lnv_node_append(ui, c_body, row);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
            (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(176.0f));
            (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Read-only field");
            (void)lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "A field to read");
            (void)lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, true);
            (void)lnv_node_append(ui, row, tf);
        }
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
            (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(176.0f));
            (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Disabled field");
            (void)lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "A disabled field");
            (void)lnv_node_set_bool(ui, tf, LNV_PROP_ENABLED, false);
            (void)lnv_node_append(ui, row, tf);
        }
        (void)lnv_node_append(ui, c_body, row);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Tooltip Preview (hover controls above or inspect widget below)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_TOOLTIP, &tt) == LNV_OK) {
        (void)lnv_node_set_string(ui, tt, LNV_PROP_TEXT, "Tooltip popup surface: inherits theme and density.");
        (void)lnv_node_append(ui, c_body, tt);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "DateTimePicker (Date / Time / Both) & Calendar", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        static const struct { uint32_t parts; const char *value, *name; } boxes[3] = {
            {LNV_PROP_PARTS_DATE, "2026-12-25", "Day"}, {LNV_PROP_PARTS_TIME, "09:05", "Time"},
            {LNV_PROP_PARTS_DATE_TIME, "2026-12-25T14:30", "Day and time"},
        };
        uint32_t i;
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
        for (i = 0u; i < 3u; ++i) {
            LnvNode box = {0u};
            if (lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &box) != LNV_OK) break;
            (void)lnv_node_set_enum(ui, box, LNV_PROP_PARTS, boxes[i].parts);
            (void)lnv_node_set_string(ui, box, LNV_PROP_DATE_TIME, boxes[i].value);
            (void)lnv_node_set_string(ui, box, LNV_PROP_ACCESSIBLE_NAME, boxes[i].name);
            (void)lnv_node_append(ui, row, box);
        }
        (void)lnv_node_append(ui, c_body, row);
    }
    if (lnv_node_create(ui, LNV_WIDGET_CALENDAR, &cal) == LNV_OK) {
        (void)lnv_node_set_string(ui, cal, LNV_PROP_DATE, "2026-12-25");
        (void)lnv_node_set_bool(ui, cal, LNV_PROP_SHOW_WEEK_NUMBERS, true);
        (void)lnv_node_set_enum(ui, cal, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START);
        (void)lnv_node_append(ui, c_body, cal);
    }
    gal_build_colors_and_fonts(ui, page);
}

static void gal_build_media_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, row = {0u}, cv = {0u};
    static const char *const fit_names[5] = {"contain", "cover", "fill", "none", "scaleDown"};
    int i;

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Image (5 fit modes + tint)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
        for (i = 0; i < 5; ++i) {
            LnvNode col = {0u}, im = {0u};
            if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK) {
                (void)lnv_node_set_float(ui, col, LNV_PROP_GAP, 3.0f);
                if (lnv_node_create(ui, LNV_WIDGET_IMAGE, &im) == LNV_OK) {
                    LnvValue sv;
                    memset(&sv, 0, sizeof(sv));
                    sv.type = LNV_VALUE_IMAGE;
                    sv.u.image = st->sample_image;
                    (void)lnv_node_set(ui, im, LNV_PROP_SOURCE, &sv);
                    (void)lnv_node_set_enum(ui, im, LNV_PROP_FIT, (uint32_t)i);
                    (void)lnv_node_set_length(ui, im, LNV_PROP_WIDTH, lnv_length_dp(64.0f));
                    (void)lnv_node_set_length(ui, im, LNV_PROP_HEIGHT, lnv_length_dp(44.0f));
                    if (i == 4) {
                        (void)lnv_node_set_color(ui, im, LNV_PROP_TINT, lnv_color8(147u, 197u, 253u, 255u));
                    }
                    (void)lnv_node_append(ui, col, im);
                }
                (void)lnv_node_append(ui, col, gal_make_text(ui, fit_names[i], 11.0f));
                (void)lnv_node_append(ui, row, col);
            }
        }
        (void)lnv_node_append(ui, c_body, row);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Canvas (lnv_ui_canvas_set_draw + default clip=true)", &c_body));
    if (lnv_node_create(ui, LNV_WIDGET_CANVAS, &cv) == LNV_OK) {
        (void)lnv_node_set_length(ui, cv, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_length(ui, cv, LNV_PROP_HEIGHT, lnv_length_dp(96.0f));
        (void)lnv_ui_canvas_set_draw(ui, cv, gal_canvas_draw_chart, NULL);
        (void)lnv_node_append(ui, c_body, cv);
    }
}

static void gal_build_text_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u};
    static const struct {
        const char *label;
        const char *sample;
        const char *lang;
    } rows[] = {
        {"Latin + Diacritics", "Cafe\xCC\x81 na\xC3\xAFve — 0123456789 (fi fl)", "en"},
        {"Cyrillic & Greek", "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xD0\xBC\xD0\xB8\xD1\x80  /  \xCE\x91\xCE\xB2\xCE\xB3\xCE\xB4\xCE\xB5 \xCE\x9A\xCF\x8C\xCF\x83\xCE\xBC\xCE\xBF\xCF\x82", "ru"},
        {"CJK (zh-Hans / ja)", "\xE7\x9B\xB4\xE9\xAA\xA8\xE6\xB5\xB7 \xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87  /  \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\x8B\xE3\x81\xAA  /  \xED\x95\x9C\xEA\xB8\x80", "zh-Hans"},
        {"RTL (Arabic / Hebrew)", "\xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9 1234  /  \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 5678", "ar"},
        {"Complex (Devanagari / Thai)", "\xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x87  /  \xE0\xB8\xAA\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\xAA\xE0\xB8\x94\xE0\xB8\xB5", "hi"},
        {"Emoji & Replacement", "\xF0\x9F\x98\x80 \xF0\x9F\x8E\x89 \xEF\xBF\xBD (.notdef fallback check)", "en"},
    };
    size_t i;

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Text §9 Multi-Script & Bidi Showcase", &c_body));
    for (i = 0u; i < sizeof(rows) / sizeof(rows[0]); ++i) {
        LnvNode r = {0u}, lbl, txt;
        if (lnv_node_create(ui, LNV_WIDGET_ROW, &r) == LNV_OK) {
            (void)lnv_node_set_float(ui, r, LNV_PROP_GAP, 10.0f);
            lbl = gal_make_text(ui, rows[i].label, 11.0f);
            (void)lnv_node_set_length(ui, lbl, LNV_PROP_WIDTH, lnv_length_dp(130.0f));
            (void)lnv_node_set_color(ui, lbl, LNV_PROP_FOREGROUND, lnv_color8(100u, 116u, 139u, 255u));
            txt = gal_make_text(ui, rows[i].sample, 13.0f);
            (void)lnv_node_set_string(ui, txt, LNV_PROP_LANG, rows[i].lang);
            (void)lnv_node_append(ui, r, lbl);
            (void)lnv_node_append(ui, r, txt);
            (void)lnv_node_append(ui, c_body, r);
        }
    }

    /* RFC-0045: Ellipsis placement, justified paragraph, decorations, and selectable Text. */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "Overflow, Justify, Decorations & Selectable Text", &c_body));
    {
        static const struct { const char *lbl; LnvTextOverflow ov; } ovs[3] = {
            {"End", LNV_TEXT_OVERFLOW_ELLIPSIS},
            {"Start", LNV_TEXT_OVERFLOW_ELLIPSIS_START},
            {"Middle", LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE},
        };
        LnvNode t, row;
        LnvValue vf;
        for (i = 0u; i < 3u; ++i) {
            if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
                LnvNode lbl = gal_make_text(ui, ovs[i].lbl, 11.0f);
                (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
                (void)lnv_node_set_length(ui, lbl, LNV_PROP_WIDTH, lnv_length_dp(60.0f));
                t = gal_make_text(ui, "/projects/lunivect/docs/rfc/0045-text-overflow-justify-decorations.md", 12.0f);
                (void)lnv_node_set_length(ui, t, LNV_PROP_WIDTH, lnv_length_dp(240.0f));
                (void)lnv_node_set_enum(ui, t, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE);
                (void)lnv_node_set_enum(ui, t, LNV_PROP_TEXT_OVERFLOW, ovs[i].ov);
                (void)lnv_node_append(ui, row, lbl);
                (void)lnv_node_append(ui, row, t);
                (void)lnv_node_append(ui, c_body, row);
            }
        }
        t = gal_make_text(ui,
            "Justified paragraphs distribute extra space evenly across word gaps and CJK boundaries, leaving the last line aligned to start.",
            12.0f);
        (void)lnv_node_set_length(ui, t, LNV_PROP_WIDTH, lnv_length_dp(310.0f));
        (void)lnv_node_set_enum(ui, t, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_JUSTIFY);
        (void)lnv_node_append(ui, c_body, t);

        if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
            static const struct { const char *txt; uint32_t dec; LnvTextDecorationStyle st; LnvColor8 col; } decs[4] = {
                {"Wavy spell", LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_WAVY, {220u, 38u, 38u, 255u}},
                {"Dashed note", LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DASHED, {37u, 99u, 235u, 255u}},
                {"Double total", LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOUBLE, {22u, 163u, 74u, 255u}},
                {"Overline", LNV_TEXT_OVERLINE, LNV_TEXT_DECORATION_SOLID, {147u, 51u, 234u, 255u}},
            };
            (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 14.0f);
            for (i = 0u; i < 4u; ++i) {
                t = gal_make_text(ui, decs[i].txt, 13.0f);
                vf = lnv_value_flags(decs[i].dec);
                (void)lnv_node_set(ui, t, LNV_PROP_TEXT_DECORATION, &vf);
                (void)lnv_node_set_enum(ui, t, LNV_PROP_TEXT_DECORATION_STYLE, decs[i].st);
                (void)lnv_node_set_color(ui, t, LNV_PROP_TEXT_DECORATION_COLOR, decs[i].col);
                (void)lnv_node_append(ui, row, t);
            }
            (void)lnv_node_append(ui, c_body, row);
        }

        t = gal_make_text(ui, "Selectable Text: drag, double-click, or press Ctrl+C to copy.", 12.0f);
        (void)lnv_node_set_bool(ui, t, LNV_PROP_SELECTABLE, true);
        (void)lnv_node_append(ui, c_body, t);
    }

    /* RFC-0048: EffectText gradient title, outlined subtitle, karaoke wipe, and looping marquee. */
    (void)lnv_node_append(ui, page, gal_make_card(ui, "Text Effects (Gradient / Outline / Karaoke / Marquee)", &c_body));
    {
        LnvNode et = {0u};
        static const LnvGradientStop gstops[3] = {
            {0.0f, {37u, 99u, 235u, 255u}},
            {0.5f, {147u, 51u, 234u, 255u}},
            {1.0f, {236u, 72u, 153u, 255u}},
        };
        LnvPaint grad;
        LnvValue vb;

        if (lnv_node_create(ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK) {
            memset(&grad, 0, sizeof(grad));
            grad.kind = LNV_PAINT_LINEAR_GRADIENT;
            grad.p0 = lnv_vec2(0.0f, 0.0f);
            grad.p1 = lnv_vec2(260.0f, 0.0f);
            grad.stops = gstops;
            grad.stop_count = 3u;
            grad.spread = LNV_GRADIENT_PAD;
            vb = lnv_value_brush(grad);
            (void)lnv_node_set_string(ui, et, LNV_PROP_TEXT, "Gradient Display Title");
            (void)lnv_node_set_float(ui, et, LNV_PROP_FONT_SIZE, 20.0f);
            (void)lnv_node_set_int(ui, et, LNV_PROP_FONT_WEIGHT, 700);
            (void)lnv_node_set(ui, et, LNV_PROP_TEXT_PAINT, &vb);
            (void)lnv_node_append(ui, c_body, et);
        }

        if (lnv_node_create(ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK) {
            (void)lnv_node_set_string(ui, et, LNV_PROP_TEXT, "Outlined Subtitle \xE6\x8F\x8F\xE8\xBE\xB9\xE5\xAD\x97\xE5\xB9\x95");
            (void)lnv_node_set_float(ui, et, LNV_PROP_FONT_SIZE, 15.0f);
            (void)lnv_node_set_int(ui, et, LNV_PROP_FONT_WEIGHT, 700);
            (void)lnv_node_set_color(ui, et, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u));
            (void)lnv_node_set_float(ui, et, LNV_PROP_TEXT_OUTLINE_WIDTH, 2.0f);
            (void)lnv_node_set_color(ui, et, LNV_PROP_TEXT_OUTLINE_COLOR, lnv_color8(15u, 23u, 42u, 255u));
            (void)lnv_node_append(ui, c_body, et);
        }

        if (lnv_node_create(ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK) {
            (void)lnv_node_set_string(ui, et, LNV_PROP_TEXT, "Karaoke wipe progress across lyrics");
            (void)lnv_node_set_float(ui, et, LNV_PROP_FONT_SIZE, 14.0f);
            (void)lnv_node_set_int(ui, et, LNV_PROP_FONT_WEIGHT, 600);
            (void)lnv_node_set_color(ui, et, LNV_PROP_FOREGROUND, lnv_color8(37u, 99u, 235u, 255u));
            (void)lnv_node_set_enum(ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_WIPE);
            (void)lnv_node_set_float(ui, et, LNV_PROP_TEXT_REVEAL, 0.55f);
            (void)lnv_node_set_color(ui, et, LNV_PROP_TEXT_REST_COLOR, lnv_color8(148u, 163u, 184u, 255u));
            (void)lnv_node_append(ui, c_body, et);
        }

        if (lnv_node_create(ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK) {
            (void)lnv_node_set_string(ui, et, LNV_PROP_TEXT,
                                      "Now Playing: Lunivect EffectText Marquee with Smooth 16 DIP Edge Fades");
            (void)lnv_node_set_float(ui, et, LNV_PROP_FONT_SIZE, 13.0f);
            (void)lnv_node_set_length(ui, et, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
            (void)lnv_node_set_enum(ui, et, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE);
            (void)lnv_node_set_enum(ui, et, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
            (void)lnv_node_set_bool(ui, et, LNV_PROP_MARQUEE, true);
            (void)lnv_node_set_float(ui, et, LNV_PROP_MARQUEE_SPEED, 40.0f);
            (void)lnv_node_set_float(ui, et, LNV_PROP_MARQUEE_GAP, 48.0f);
            (void)lnv_node_append(ui, c_body, et);
        }
    }
}

static void gal_build_dpi_theme_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, cv = {0u};

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Typography Scale & Pixel-Snapped Hairlines", &c_body));
    (void)lnv_node_append(ui, c_body, gal_make_text(ui, "20 dp — Display Heading", 20.0f));
    (void)lnv_node_append(ui, c_body, gal_make_text(ui, "14 dp — Standard UI Body Copy (100% / 125% / 150% / 200%)", 14.0f));
    (void)lnv_node_append(ui, c_body, gal_make_text(ui, "11 dp — Caption & Secondary Metadata", 11.0f));
    if (lnv_node_create(ui, LNV_WIDGET_CANVAS, &cv) == LNV_OK) {
        (void)lnv_node_set_length(ui, cv, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_length(ui, cv, LNV_PROP_HEIGHT, lnv_length_dp(44.0f));
        (void)lnv_ui_canvas_set_draw(ui, cv, gal_canvas_draw_dpi_grid, NULL);
        (void)lnv_node_append(ui, c_body, cv);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Theme & Density Controls", &c_body));
    (void)lnv_node_append(ui, c_body,
                          gal_make_text(ui, "Use the top toolbar to switch Light / Dark / High Contrast and Compact / Regular / Comfortable live.",
                                        12.0f));
}

/* ==== Page 8: Extended Widgets (ListView & SplitView, T3-UI-03) ============================== */

static uint32_t gal_lm_count(const LnvListModel *m)
{
    return ((const LnvGalleryListModel *)m)->count;
}

static uint64_t gal_lm_key(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    return (uint64_t)index + 1u;
}

static uint32_t gal_lm_index_of_key(const LnvListModel *m, uint64_t key)
{
    const LnvGalleryListModel *gm = (const LnvGalleryListModel *)m;
    if (key == 0u || key > (uint64_t)gm->count) return LNV_LIST_NO_INDEX;
    return (uint32_t)(key - 1u);
}

static LnvResult gal_lm_subscribe(LnvListModel *m, LnvListModelChangedFn cb, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(cb);
    LNV_UNUSED(user);
    if (out_token != NULL) *out_token = 1u;
    return LNV_OK;
}

static void gal_lm_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static const LnvListModelVtbl g_gal_lm_vtbl = {
    (uint32_t)sizeof(LnvListModelVtbl),
    gal_lm_count,
    gal_lm_key,
    NULL,
    gal_lm_index_of_key,
    gal_lm_subscribe,
    gal_lm_unsubscribe,
};

static void gal_format_track_title(uint32_t index, char *buf, size_t cap)
{
    static const char *const titles[8] = {
        "Nocturne in E-flat",   "Prelude in C Minor",  "Autumn Resonance",    "Midnight Etude",
        "Glass Harbor",         "Acoustic Horizon",    "Still Water Suite",   "Solstice Variations",
    };
    snprintf(buf, cap, "%04u  %s", (unsigned)(index + 1u), titles[index % 8u]);
}

static void gal_format_track_meta(uint32_t index, char *buf, size_t cap)
{
    static const char *const codecs[4] = {"FLAC 96kHz/24b", "Opus 320 kbps", "WAV 48kHz/24b", "FLAC 44.1kHz/16b"};
    unsigned mins = 2u + (index % 5u);
    unsigned secs = (index * 17u) % 60u;
    snprintf(buf, cap, "Track #%u  |  %s  |  %u:%02u", (unsigned)(index + 1u), codecs[index % 4u], mins, secs);
}

static LnvResult gal_lv_create_item(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvNode row = {0u}, badge = {0u}, txt = {0u};
    LnvResult r;
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);

    r = lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
    (void)lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
    gal_set_padding(ui, row, 8.0f, 3.0f, 8.0f, 3.0f);

    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &badge) == LNV_OK) {
        (void)lnv_node_set_length(ui, badge, LNV_PROP_WIDTH, lnv_length_dp(6.0f));
        (void)lnv_node_set_length(ui, badge, LNV_PROP_HEIGHT, lnv_length_dp(14.0f));
        gal_set_border(ui, badge, lnv_color8(0u, 0u, 0u, 0u), 0.0f, 3.0f);
        (void)lnv_node_append(ui, row, badge);
    }
    if (lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK) {
        (void)lnv_node_set_float(ui, txt, LNV_PROP_FONT_SIZE, 12.0f);
        (void)lnv_node_append(ui, row, txt);
    }
    *out_node = row;
    return LNV_OK;
}

static void gal_lv_bind_item(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    static const LnvColor8 palette[4] = {
        {59u, 130u, 246u, 255u},
        {16u, 185u, 129u, 255u},
        {245u, 158u, 11u, 255u},
        {139u, 92u, 246u, 255u},
    };
    LnvNode badge = lnv_node_first_child(ui, item);
    LnvNode txt = badge.id != 0u ? lnv_node_next_sibling(ui, badge) : (LnvNode){0u};
    char line[96];
    LNV_UNUSED(model);
    LNV_UNUSED(user);

    if (badge.id != 0u) gal_set_bg(ui, badge, palette[index % 4u]);
    if (txt.id != 0u) {
        gal_format_track_title(index, line, sizeof(line));
        (void)lnv_node_set_string(ui, txt, LNV_PROP_TEXT, line);
    }
}

static void gal_on_ext_selection_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    uint32_t sel = 0u;
    char title[96], meta[128];
    LNV_UNUSED(ev);
    if (st == NULL || st->ext_list_view.id == 0u) return;
    if (lnv_list_view_selected_indices(ui, st->ext_list_view, &sel, 1u) > 0u) {
        gal_format_track_title(sel, title, sizeof(title));
        gal_format_track_meta(sel, meta, sizeof(meta));
    } else {
        snprintf(title, sizeof(title), "No track selected");
        snprintf(meta, sizeof(meta), "Click a row or press Up/Down to select");
    }
    if (st->ext_detail_title.id != 0u) (void)lnv_node_set_string(ui, st->ext_detail_title, LNV_PROP_TEXT, title);
    if (st->ext_detail_meta.id != 0u) (void)lnv_node_set_string(ui, st->ext_detail_meta, LNV_PROP_TEXT, meta);
}

static void gal_build_extended_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode hsplit = {0u}, lv = {0u}, vsplit = {0u};
    LnvNode top_panel = {0u}, top_col = {0u}, bot_panel = {0u}, bot_col = {0u};
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t init_sel = 2u;
    char title[96], meta[128];

    st->ext_model.base.vtbl = &g_gal_lm_vtbl;
    st->ext_model.count = 2000u;

    if (lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &hsplit) != LNV_OK) return;
    (void)lnv_node_set_length(ui, hsplit, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
    (void)lnv_node_set_length(ui, hsplit, LNV_PROP_HEIGHT, lnv_length_dp(300.0f));
    (void)lnv_node_set_enum(ui, hsplit, LNV_PROP_ORIENTATION, 0u); /* horizontal */
    (void)lnv_node_set_float(ui, hsplit, LNV_PROP_SPLITTER_THICKNESS, 6.0f);
    gal_set_border(ui, hsplit, lnv_color8(148u, 163u, 184u, 96u), 1.0f, 6.0f);

    /* Left pane: virtualized ListView (2,000 tracks, fixed 28 dp row height). */
    if (lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK) {
        (void)lnv_node_set_length(ui, lv, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(230.0f));
        (void)lnv_node_set_length(ui, lv, LNV_PROP_SPLIT_VIEW_MIN_SIZE, lnv_length_dp(110.0f));
        (void)lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 28.0f);
        (void)lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 1u); /* single */
        del.create_item = gal_lv_create_item;
        del.bind_item = gal_lv_bind_item;
        del.user = st;
        (void)lnv_list_view_set_delegate(ui, lv, &del);
        (void)lnv_list_view_set_model(ui, lv, &st->ext_model.base);
        (void)lnv_list_view_set_selection(ui, lv, &init_sel, 1u);
        (void)lnv_node_on(ui, lv, LNV_UI_EVENT_SELECTION_CHANGE, 0u, gal_on_ext_selection_change, st, NULL);
        (void)lnv_node_append(ui, hsplit, lv);
        st->ext_list_view = lv;
    }

    /* Right pane: nested vertical SplitView with Inspector (top) and Info (bottom). */
    if (lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &vsplit) == LNV_OK) {
        (void)lnv_node_set_enum(ui, vsplit, LNV_PROP_ORIENTATION, 1u); /* vertical */
        (void)lnv_node_set_length(ui, vsplit, LNV_PROP_SPLIT_VIEW_MIN_SIZE, lnv_length_dp(120.0f));
        (void)lnv_node_set_float(ui, vsplit, LNV_PROP_SPLITTER_THICKNESS, 6.0f);

        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &top_panel) == LNV_OK) {
            (void)lnv_node_set_length(ui, top_panel, LNV_PROP_SPLIT_VIEW_MIN_SIZE, lnv_length_dp(72.0f));
            gal_set_padding(ui, top_panel, 10.0f, 8.0f, 10.0f, 8.0f);
            if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &top_col) == LNV_OK) {
                LnvNode hdr = gal_make_text(ui, "Selected Track", 13.0f);
                (void)lnv_node_set_int(ui, hdr, LNV_PROP_FONT_WEIGHT, 600);
                (void)lnv_node_set_float(ui, top_col, LNV_PROP_GAP, 6.0f);
                (void)lnv_node_append(ui, top_col, hdr);

                gal_format_track_title(init_sel, title, sizeof(title));
                gal_format_track_meta(init_sel, meta, sizeof(meta));
                st->ext_detail_title = gal_make_text(ui, title, 14.0f);
                st->ext_detail_meta = gal_make_text(ui, meta, 11.0f);
                (void)lnv_node_set_color(ui, st->ext_detail_meta, LNV_PROP_FOREGROUND, lnv_color8(100u, 116u, 139u, 255u));
                (void)lnv_node_append(ui, top_col, st->ext_detail_title);
                (void)lnv_node_append(ui, top_col, st->ext_detail_meta);
                (void)lnv_node_append(ui, top_panel, top_col);
            }
            (void)lnv_node_append(ui, vsplit, top_panel);
        }

        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &bot_panel) == LNV_OK) {
            gal_set_padding(ui, bot_panel, 10.0f, 8.0f, 10.0f, 8.0f);
            if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &bot_col) == LNV_OK) {
                LnvNode hdr = gal_make_text(ui, "Virtualization & SplitView", 13.0f);
                (void)lnv_node_set_int(ui, hdr, LNV_PROP_FONT_WEIGHT, 600);
                (void)lnv_node_set_float(ui, bot_col, LNV_PROP_GAP, 4.0f);
                (void)lnv_node_append(ui, bot_col, hdr);
                (void)lnv_node_append(ui, bot_col,
                                      gal_make_text(ui, "2,000 rows via LnvListModel (O(1) fixed 28 dp)", 11.0f));
                (void)lnv_node_append(ui, bot_col,
                                      gal_make_text(ui, "Drag splitters or press arrows to resize panes", 11.0f));
                (void)lnv_node_append(ui, bot_panel, bot_col);
            }
            (void)lnv_node_append(ui, vsplit, bot_panel);
        }

        (void)lnv_node_append(ui, hsplit, vsplit);
    }

    (void)lnv_node_append(ui, page, hsplit);
}

/* ==== Shell & Public API ===================================================================== */

static LnvNode gal_make_chrome_button(LnvUi *ui, const char *icon_name, const char *cmd_name, LnvWindowHit hit)
{
    LnvNode btn = {0u}, ico = {0u};
    LnvNode null_scope = {0u};
    LnvCommand cmd = {0u};
    LnvValue v;
    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) != LNV_OK) return btn;
    (void)lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(34.0f));
    (void)lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(28.0f));
    (void)lnv_node_set_enum(ui, btn, LNV_PROP_VARIANT, 2u); /* ghost */
    (void)lnv_node_set_enum(ui, btn, LNV_PROP_WINDOW_CHROME, hit);
    if (lnv_ui_find_command(ui, cmd_name, null_scope, &cmd) == LNV_OK) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_COMMAND;
        v.u.command = cmd;
        (void)lnv_node_set(ui, btn, LNV_PROP_COMMAND, &v);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK) {
        (void)lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, icon_name);
        (void)lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 13.0f);
        (void)lnv_node_append(ui, btn, ico);
    }
    return btn;
}

static void gal_cleanup_overlays(LnvGalleryState *st)
{
    if (st == NULL || st->ui == NULL) return;
    if (st->ov_dialog.id != 0u) {
        if (lnv_dialog_is_open(st->ui, st->ov_dialog)) {
            lnv_dialog_close(st->ui, st->ov_dialog, LNV_DIALOG_RESULT_CANCEL);
        }
        if (lnv_node_is_valid(st->ui, st->ov_dialog)) {
            (void)lnv_node_destroy(st->ui, st->ov_dialog);
        }
        st->ov_dialog.id = 0u;
    }
    if (st->ov_menu.id != 0u) {
        lnv_menu_close(st->ui, st->ov_menu);
        if (lnv_node_is_valid(st->ui, st->ov_menu)) {
            (void)lnv_node_destroy(st->ui, st->ov_menu);
        }
        st->ov_menu.id = 0u;
    }
    if (st->ov_submenu.id != 0u) {
        lnv_menu_close(st->ui, st->ov_submenu);
        if (lnv_node_is_valid(st->ui, st->ov_submenu)) {
            (void)lnv_node_destroy(st->ui, st->ov_submenu);
        }
        st->ov_submenu.id = 0u;
    }
    st->ov_tab_view.id = 0u;
    st->ov_menu_btn.id = 0u;
    st->ov_dialog_btn.id = 0u;
    st->ov_status_text.id = 0u;
}

static void gal_on_open_menu_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    (void)ev;
    if (st != NULL && st->ov_menu.id != 0u && st->ov_menu_btn.id != 0u) {
        (void)lnv_menu_open(ui, st->ov_menu, st->ov_menu_btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 4.0f));
    }
}

static void gal_on_open_dialog_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    (void)ev;
    if (st != NULL && st->ov_dialog.id != 0u && st->ov_dialog_btn.id != 0u) {
        (void)lnv_dialog_open(ui, st->ov_dialog, st->ov_dialog_btn);
    }
}

static void gal_on_dialog_accept_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    (void)ev;
    if (st != NULL && st->ov_dialog.id != 0u) {
        lnv_dialog_close(ui, st->ov_dialog, LNV_DIALOG_RESULT_ACCEPT);
    }
}

static void gal_on_dialog_cancel_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    (void)ev;
    if (st != NULL && st->ov_dialog.id != 0u) {
        lnv_dialog_close(ui, st->ov_dialog, LNV_DIALOG_RESULT_CANCEL);
    }
}

static void gal_on_dialog_closed(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    const LnvDialogCloseEventArgs *a = (const LnvDialogCloseEventArgs *)ev->args;
    if (st != NULL && st->ov_status_text.id != 0u && a != NULL) {
        (void)lnv_node_set_string(ui, st->ov_status_text, LNV_PROP_TEXT,
                                  a->result == LNV_DIALOG_RESULT_ACCEPT ? "Dialog accepted" : "Dialog cancelled");
    }
}

static void gal_on_menu_item_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    (void)ev;
    if (st != NULL && st->ov_status_text.id != 0u) {
        (void)lnv_node_set_string(ui, st->ov_status_text, LNV_PROP_TEXT, "Menu action executed");
    }
}

static void gal_build_overlays_page(LnvGalleryState *st, LnvNode parent)
{
    LnvUi *ui = st->ui;
    LnvNode bar, mbtn, dbtn, status, tv, p0, p1, p2, col0, tf0, cb0, col1, s1, s2;
    LnvNode menu, sub, mi1, sep, mi2, mi3, smi1, smi2;
    LnvNode dlg, dcol, drow, dok, dcancel;
    LnvValue v;

    /* Action bar with Menu trigger, Dialog trigger, and live status readout. */
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &bar) == LNV_OK) {
        (void)lnv_node_set_float(ui, bar, LNV_PROP_GAP, 8.0f);
        (void)lnv_node_set_enum(ui, bar, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
        if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &mbtn) == LNV_OK) {
            (void)lnv_node_set_string(ui, mbtn, LNV_PROP_TEXT, "Open Menu");
            (void)lnv_node_on(ui, mbtn, LNV_UI_EVENT_CLICK, 0u, gal_on_open_menu_click, st, NULL);
            (void)lnv_node_append(ui, bar, mbtn);
            st->ov_menu_btn = mbtn;
        }
        if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &dbtn) == LNV_OK) {
            (void)lnv_node_set_string(ui, dbtn, LNV_PROP_TEXT, "Open Dialog");
            (void)lnv_node_set_enum(ui, dbtn, LNV_PROP_VARIANT, 0u); /* primary */
            (void)lnv_node_on(ui, dbtn, LNV_UI_EVENT_CLICK, 0u, gal_on_open_dialog_click, st, NULL);
            (void)lnv_node_append(ui, bar, dbtn);
            st->ov_dialog_btn = dbtn;
        }
        status = gal_make_text(ui, "Ready", 12.0f);
        if (status.id != 0u) {
            (void)lnv_node_append(ui, bar, status);
            st->ov_status_text = status;
        }
        (void)lnv_node_append(ui, parent, bar);
    }

    /* Detached Menu + Submenu. */
    if (lnv_node_create(ui, LNV_WIDGET_MENU, &sub) == LNV_OK) {
        st->ov_submenu = sub;
        if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &smi1) == LNV_OK) {
            (void)lnv_node_set_string(ui, smi1, LNV_PROP_TEXT, "FLAC 24-bit");
            (void)lnv_node_on(ui, smi1, LNV_UI_EVENT_CLICK, 0u, gal_on_menu_item_click, st, NULL);
            (void)lnv_node_append(ui, sub, smi1);
        }
        if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &smi2) == LNV_OK) {
            (void)lnv_node_set_string(ui, smi2, LNV_PROP_TEXT, "Opus 192 kbps");
            (void)lnv_node_on(ui, smi2, LNV_UI_EVENT_CLICK, 0u, gal_on_menu_item_click, st, NULL);
            (void)lnv_node_append(ui, sub, smi2);
        }
    }
    if (lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK) {
        st->ov_menu = menu;
        if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi1) == LNV_OK) {
            (void)lnv_node_set_string(ui, mi1, LNV_PROP_TEXT, "Gapless Playback");
            (void)lnv_node_set_bool(ui, mi1, LNV_PROP_CHECKABLE, true);
            (void)lnv_node_set_bool(ui, mi1, LNV_PROP_CHECKED, true);
            (void)lnv_node_on(ui, mi1, LNV_UI_EVENT_CLICK, 0u, gal_on_menu_item_click, st, NULL);
            (void)lnv_node_append(ui, menu, mi1);
        }
        if (lnv_node_create(ui, LNV_WIDGET_MENU_SEPARATOR, &sep) == LNV_OK) {
            (void)lnv_node_append(ui, menu, sep);
        }
        if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi2) == LNV_OK) {
            (void)lnv_node_set_string(ui, mi2, LNV_PROP_TEXT, "Export Audio");
            v.type = LNV_VALUE_NODE;
            v.u.node = st->ov_submenu;
            (void)lnv_node_set(ui, mi2, LNV_PROP_SUBMENU, &v);
            (void)lnv_node_append(ui, menu, mi2);
        }
        if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi3) == LNV_OK) {
            (void)lnv_node_set_string(ui, mi3, LNV_PROP_TEXT, "Normalize Peak");
            (void)lnv_node_set_string(ui, mi3, LNV_PROP_SHORTCUT_TEXT, "Ctrl+N");
            (void)lnv_node_on(ui, mi3, LNV_UI_EVENT_CLICK, 0u, gal_on_menu_item_click, st, NULL);
            (void)lnv_node_append(ui, menu, mi3);
        }
    }

    /* Detached Modal Dialog. */
    if (lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg) == LNV_OK) {
        st->ov_dialog = dlg;
        (void)lnv_node_set_string(ui, dlg, LNV_PROP_TITLE, "Audio Output Settings");
        (void)lnv_node_set_length(ui, dlg, LNV_PROP_WIDTH, lnv_length_dp(320.0f));
        (void)lnv_node_on(ui, dlg, LNV_UI_EVENT_CLOSE, 0u, gal_on_dialog_closed, st, NULL);
        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &dcol) == LNV_OK) {
            (void)lnv_node_set_float(ui, dcol, LNV_PROP_GAP, 10.0f);
            (void)lnv_node_append(ui, dcol, gal_make_text(ui, "Switch to exclusive WASAPI bit-perfect mode?", 13.0f));
            if (lnv_node_create(ui, LNV_WIDGET_ROW, &drow) == LNV_OK) {
                (void)lnv_node_set_float(ui, drow, LNV_PROP_GAP, 8.0f);
                (void)lnv_node_set_enum(ui, drow, LNV_PROP_MAIN_ALIGN, LNV_PROP_MAIN_ALIGN_END);
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &dcancel) == LNV_OK) {
                    (void)lnv_node_set_string(ui, dcancel, LNV_PROP_TEXT, "Cancel");
                    (void)lnv_node_on(ui, dcancel, LNV_UI_EVENT_CLICK, 0u, gal_on_dialog_cancel_click, st, NULL);
                    (void)lnv_node_append(ui, drow, dcancel);
                }
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &dok) == LNV_OK) {
                    (void)lnv_node_set_string(ui, dok, LNV_PROP_TEXT, "Apply");
                    (void)lnv_node_set_enum(ui, dok, LNV_PROP_VARIANT, 0u); /* primary */
                    (void)lnv_node_on(ui, dok, LNV_UI_EVENT_CLICK, 0u, gal_on_dialog_accept_click, st, NULL);
                    (void)lnv_node_append(ui, drow, dok);
                }
                (void)lnv_node_append(ui, dcol, drow);
            }
            (void)lnv_node_append(ui, dlg, dcol);
        }
    }

    /* TabView with 3 tabs: Overview (default), Equalizer (closable), Locked (disabled). */
    if (lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK) {
        st->ov_tab_view = tv;
        (void)lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(440.0f));
        (void)lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(230.0f));

        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &p0) == LNV_OK) {
            (void)lnv_node_set_string(ui, p0, LNV_PROP_TAB_VIEW_TITLE, "Overview");
            (void)lnv_node_set_string(ui, p0, LNV_PROP_TAB_VIEW_ICON_NAME, "info");
            gal_set_padding(ui, p0, 12.0f, 10.0f, 12.0f, 10.0f);
            if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col0) == LNV_OK) {
                (void)lnv_node_set_float(ui, col0, LNV_PROP_GAP, 8.0f);
                (void)lnv_node_append(ui, col0, gal_make_text(ui, "Inactive tab pages keep their state intact.", 13.0f));
                if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf0) == LNV_OK) {
                    (void)lnv_node_set_string(ui, tf0, LNV_PROP_TEXT, "Preserved draft");
                    (void)lnv_node_set_string(ui, tf0, LNV_PROP_ACCESSIBLE_NAME, "Draft");
                    (void)lnv_node_set_length(ui, tf0, LNV_PROP_WIDTH, lnv_length_dp(240.0f));
                    (void)lnv_node_append(ui, col0, tf0);
                }
                if (lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb0) == LNV_OK) {
                    (void)lnv_node_set_string(ui, cb0, LNV_PROP_TEXT, "Keep scroll & edit state");
                    (void)lnv_node_set_bool(ui, cb0, LNV_PROP_CHECKED, true);
                    (void)lnv_node_append(ui, col0, cb0);
                }
                (void)lnv_node_append(ui, p0, col0);
            }
            (void)lnv_node_append(ui, tv, p0);
        }

        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK) {
            (void)lnv_node_set_string(ui, p1, LNV_PROP_TAB_VIEW_TITLE, "Equalizer");
            (void)lnv_node_set_string(ui, p1, LNV_PROP_TAB_VIEW_ICON_NAME, "settings");
            (void)lnv_node_set_bool(ui, p1, LNV_PROP_TAB_VIEW_CLOSABLE, true);
            gal_set_padding(ui, p1, 12.0f, 10.0f, 12.0f, 10.0f);
            if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col1) == LNV_OK) {
                (void)lnv_node_set_float(ui, col1, LNV_PROP_GAP, 8.0f);
                (void)lnv_node_append(ui, col1, gal_make_text(ui, "10-Band Parametric EQ", 13.0f));
                if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &s1) == LNV_OK) {
                    (void)lnv_node_set_float(ui, s1, LNV_PROP_VALUE, 0.65f);
                    (void)lnv_node_set_string(ui, s1, LNV_PROP_ACCESSIBLE_NAME, "Low band");
                    (void)lnv_node_set_length(ui, s1, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
                    (void)lnv_node_append(ui, col1, s1);
                }
                if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &s2) == LNV_OK) {
                    (void)lnv_node_set_float(ui, s2, LNV_PROP_VALUE, 0.45f);
                    (void)lnv_node_set_string(ui, s2, LNV_PROP_ACCESSIBLE_NAME, "High band");
                    (void)lnv_node_set_length(ui, s2, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
                    (void)lnv_node_append(ui, col1, s2);
                }
                (void)lnv_node_append(ui, p1, col1);
            }
            (void)lnv_node_append(ui, tv, p1);
        }

        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK) {
            (void)lnv_node_set_string(ui, p2, LNV_PROP_TAB_VIEW_TITLE, "Locked");
            (void)lnv_node_set_bool(ui, p2, LNV_PROP_TAB_VIEW_DISABLED, true);
            (void)lnv_node_append(ui, tv, p2);
        }

        (void)lnv_node_append(ui, parent, tv);
    }
}

/* ==== Page 10: Pro Widgets IDE Showcase (T5-UI-08 Part 3) ==================================== */

static uint32_t gal_pro_tree_child_count(const LnvTreeModel *m, uint64_t parent_id)
{
    LNV_UNUSED(m);
    if (parent_id == LNV_TREE_ROOT_ID) return 3u;
    if (parent_id == 1ull) return 3u;
    if (parent_id == 2ull) return 2u;
    return 0u;
}

static uint64_t gal_pro_tree_child_id(const LnvTreeModel *m, uint64_t parent_id, uint32_t index)
{
    LNV_UNUSED(m);
    if (parent_id == LNV_TREE_ROOT_ID) return (uint64_t)(index + 1u);
    if (parent_id == 1ull) return 10ull + (uint64_t)index;
    if (parent_id == 2ull) return 20ull + (uint64_t)index;
    return 0ull;
}

static bool gal_pro_tree_has_children(const LnvTreeModel *m, uint64_t node_id)
{
    return gal_pro_tree_child_count(m, node_id) > 0u;
}

static const LnvTreeModelVtbl g_gal_pro_tree_vtbl = {
    (uint32_t)sizeof(LnvTreeModelVtbl),
    gal_pro_tree_child_count,
    gal_pro_tree_child_id,
    gal_pro_tree_has_children,
    NULL,
    NULL,
    NULL,
};

static LnvResult gal_pro_tree_create_item(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_item)
{
    LnvResult r;
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, out_item);
    if (r == LNV_OK) {
        (void)lnv_node_set_string(ui, *out_item, LNV_PROP_FONT_FAMILY, "monospace");
        (void)lnv_node_set_enum(ui, *out_item, LNV_PROP_DIRECTION, 1u); /* LTR file/code identifiers */
        (void)lnv_node_set_float(ui, *out_item, LNV_PROP_FONT_SIZE, 12.0f);
        (void)lnv_node_set_enum(ui, *out_item, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE);
        (void)lnv_node_set_enum(ui, *out_item, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
        (void)lnv_node_set_int(ui, *out_item, LNV_PROP_MAX_LINES, 1);
    }
    return r;
}

static void gal_pro_tree_bind_item(LnvUi *ui, LnvNode item, const LnvTreeModel *model, uint64_t node_id,
                                   uint32_t depth, bool expanded, bool has_children, void *user)
{
    const char *label = "item";
    LnvValue v_dir;
    bool is_rtl = false;
    LNV_UNUSED(model);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    switch (node_id) {
    case 1ull:  label = "src"; break;
    case 2ull:  label = "include"; break;
    case 3ull:  label = "tests"; break;
    case 10ull: label = "ui_tree.c"; break;
    case 11ull: label = "ui_layout.c"; break;
    case 12ull: label = "ui_draw.c"; break;
    case 20ull: label = "ui.h"; break;
    case 21ull: label = "ui_pro.h"; break;
    default: break;
    }
    /* Keep LTR character order while aligning against the right chevron in RTL mode. */
    if (lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v_dir) == LNV_OK &&
        v_dir.type == LNV_VALUE_ENUM && v_dir.u.bits == 2u) {
        is_rtl = true;
    }
    (void)lnv_node_set_enum(ui, item, LNV_PROP_TEXT_ALIGN, is_rtl ? LNV_TEXT_ALIGN_END : LNV_TEXT_ALIGN_START);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, label);
}

typedef struct GalProSymRow {
    const char *name;
    uint32_t bytes;
} GalProSymRow;

static const GalProSymRow g_gal_pro_syms[5] = {
    {"ui_draw", 4820u},
    {"uilay_run", 7340u},
    {"wtv_draw", 2150u},
    {"wpg_draw", 3910u},
    {"wtb_draw", 3180u},
};

static uint32_t gal_pro_tbl_count(const LnvListModel *m)
{
    LNV_UNUSED(m);
    return 5u;
}

static uint64_t gal_pro_tbl_key(const LnvListModel *m, uint32_t index)
{
    const LnvGalleryProTableModel *tm = (const LnvGalleryProTableModel *)m;
    return (index < 5u) ? (uint64_t)(tm->order[index] + 1u) : 0ull;
}

static uint32_t gal_pro_tbl_index_of_key(const LnvListModel *m, uint64_t key)
{
    const LnvGalleryProTableModel *tm = (const LnvGalleryProTableModel *)m;
    uint32_t i;
    for (i = 0u; i < 5u; ++i) {
        if ((uint64_t)(tm->order[i] + 1u) == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static const LnvListModelVtbl g_gal_pro_tbl_vtbl = {
    (uint32_t)sizeof(LnvListModelVtbl),
    gal_pro_tbl_count,
    gal_pro_tbl_key,
    NULL,
    gal_pro_tbl_index_of_key,
    NULL,
    NULL,
};

static LnvResult gal_pro_tbl_create_cell(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out_cell)
{
    LnvResult r;
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, out_cell);
    if (r == LNV_OK) {
        (void)lnv_node_set_string(ui, *out_cell, LNV_PROP_FONT_FAMILY, "monospace");
        (void)lnv_node_set_enum(ui, *out_cell, LNV_PROP_DIRECTION, 1u); /* LTR symbols & byte counts */
        (void)lnv_node_set_float(ui, *out_cell, LNV_PROP_FONT_SIZE, 12.0f);
        (void)lnv_node_set_enum(ui, *out_cell, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE);
        (void)lnv_node_set_enum(ui, *out_cell, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
        (void)lnv_node_set_int(ui, *out_cell, LNV_PROP_MAX_LINES, 1);
    }
    return r;
}

static void gal_pro_tbl_bind_cell(LnvUi *ui, LnvNode cell, const LnvListModel *model, uint32_t row_index,
                                  uint32_t column_id, void *user)
{
    const LnvGalleryProTableModel *tm = (const LnvGalleryProTableModel *)model;
    char buf[32];
    uint32_t sym_idx;
    LnvValue v_dir;
    bool is_rtl = false;
    LNV_UNUSED(user);
    if (tm == NULL || row_index >= 5u) return;
    sym_idx = tm->order[row_index];
    if (sym_idx >= 5u) sym_idx = 0u;
    if (lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v_dir) == LNV_OK &&
        v_dir.type == LNV_VALUE_ENUM && v_dir.u.bits == 2u) {
        is_rtl = true;
    }
    if (column_id == 1u) {
        /* Symbol column is START-aligned: keep LTR order while aligning to right edge in RTL. */
        (void)lnv_node_set_enum(ui, cell, LNV_PROP_TEXT_ALIGN, is_rtl ? LNV_TEXT_ALIGN_END : LNV_TEXT_ALIGN_START);
        (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, g_gal_pro_syms[sym_idx].name);
    } else {
        (void)lnv_node_set_enum(ui, cell, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_START);
        (void)snprintf(buf, sizeof(buf), "%u B", (unsigned)g_gal_pro_syms[sym_idx].bytes);
        (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, buf);
    }
}

static void gal_pro_tbl_sort(LnvGalleryProTableModel *tm, uint32_t col_id, LnvSortDirection dir)
{
    uint32_t i, j;
    tm->sort_col = col_id;
    tm->sort_dir = dir;
    for (i = 0u; i < 5u; ++i) tm->order[i] = i;
    if (dir == LNV_SORT_NONE) return;
    for (i = 0u; i < 5u; ++i) {
        for (j = i + 1u; j < 5u; ++j) {
            const GalProSymRow *a = &g_gal_pro_syms[tm->order[i]];
            const GalProSymRow *b = &g_gal_pro_syms[tm->order[j]];
            int cmp = (col_id == 1u) ? strcmp(a->name, b->name) : ((a->bytes > b->bytes) - (a->bytes < b->bytes));
            if ((dir == LNV_SORT_ASC && cmp > 0) || (dir == LNV_SORT_DESC && cmp < 0)) {
                uint32_t tmp = tm->order[i];
                tm->order[i] = tm->order[j];
                tm->order[j] = tmp;
            }
        }
    }
}

static uint32_t gal_pro_prop_count(const LnvPropertySource *src)
{
    LNV_UNUSED(src);
    return 4u;
}

static LnvResult gal_pro_prop_describe(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out_entry)
{
    LNV_UNUSED(src);
    if (out_entry == NULL || index >= 4u) return LNV_ERR_INVALID_ARGUMENT;
    *out_entry = lnv_property_entry_default();
    switch (index) {
    case 0u:
        out_entry->id = 1u;
        out_entry->group_utf8 = "Layout";
        out_entry->name_utf8 = "minimumDockSplitRatioThreshold";
        out_entry->display_name_utf8 = "minimumDockSplitRatioThreshold";
        out_entry->description_utf8 = "Minimum dock pane ratio [0.05..0.95].";
        out_entry->type = LNV_VALUE_FLOAT;
        break;
    case 1u:
        out_entry->id = 2u;
        out_entry->group_utf8 = "Layout";
        out_entry->name_utf8 = "borderThicknessOverrideDip";
        out_entry->display_name_utf8 = "borderThicknessOverrideDip";
        out_entry->description_utf8 = "Override frame border thickness (DIP).";
        out_entry->type = LNV_VALUE_FLOAT;
        break;
    case 2u:
        out_entry->id = 3u;
        out_entry->group_utf8 = "Appearance";
        out_entry->name_utf8 = "accentColor";
        out_entry->display_name_utf8 = "accentColor";
        out_entry->description_utf8 = "Primary selection and focus accent.";
        out_entry->type = LNV_VALUE_COLOR;
        break;
    case 3u:
    default:
        out_entry->id = 4u;
        out_entry->group_utf8 = "Appearance";
        out_entry->name_utf8 = "snapToPixelGrid";
        out_entry->display_name_utf8 = "snapToPixelGrid";
        out_entry->description_utf8 = "Align strokes to physical pixel grid.";
        out_entry->type = LNV_VALUE_BOOL;
        break;
    }
    return LNV_OK;
}

static LnvResult gal_pro_prop_get(const LnvPropertySource *src, uint32_t id, LnvValue *out_val)
{
    const LnvGalleryProPropSource *ps = (const LnvGalleryProPropSource *)src;
    if (ps == NULL || out_val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_val, 0, sizeof(*out_val));
    switch (id) {
    case 1u: out_val->type = LNV_VALUE_FLOAT; out_val->u.f = ps->split_ratio; return LNV_OK;
    case 2u: out_val->type = LNV_VALUE_FLOAT; out_val->u.f = ps->border_dip; return LNV_OK;
    case 3u: out_val->type = LNV_VALUE_COLOR; out_val->u.color = ps->accent_col; return LNV_OK;
    case 4u: out_val->type = LNV_VALUE_BOOL; out_val->u.b = ps->snap_grid; return LNV_OK;
    default: return LNV_ERR_NOT_FOUND;
    }
}

static void gal_on_pro_table_sort_request(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    const LnvTableSortRequestArgs *args;
    if (st == NULL || ev == NULL || ev->args == NULL || st->pro_table.id == 0u) return;
    args = (const LnvTableSortRequestArgs *)ev->args;
    gal_pro_tbl_sort(&st->pro_table_model, args->column_id, args->direction);
    (void)lnv_table_view_commit_sort(ui, st->pro_table, args->sort_epoch, args->column_id, args->direction, NULL);
}

static LnvResult gal_pro_prop_set(LnvPropertySource *src, uint32_t id, const LnvValue *val)
{
    LnvGalleryProPropSource *ps = (LnvGalleryProPropSource *)src;
    if (ps == NULL || val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    switch (id) {
    case 1u:
        if (val->type != LNV_VALUE_FLOAT || !isfinite(val->u.f) || val->u.f < 0.05f || val->u.f > 0.95f) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        ps->split_ratio = val->u.f;
        return LNV_OK;
    case 2u:
        if (val->type != LNV_VALUE_FLOAT || !isfinite(val->u.f) || val->u.f < 0.0f || val->u.f > 8.0f) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        ps->border_dip = val->u.f;
        return LNV_OK;
    case 3u:
        if (val->type != LNV_VALUE_COLOR) return LNV_ERR_INVALID_ARGUMENT;
        ps->accent_col = val->u.color;
        return LNV_OK;
    case 4u:
        if (val->type != LNV_VALUE_BOOL) return LNV_ERR_INVALID_ARGUMENT;
        ps->snap_grid = val->u.b;
        return LNV_OK;
    default:
        return LNV_ERR_NOT_FOUND;
    }
}

static const LnvPropertySourceVtbl g_gal_pro_prop_vtbl = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    gal_pro_prop_count,
    gal_pro_prop_describe,
    gal_pro_prop_get,
    gal_pro_prop_set,
};

static void gal_on_pro_toast_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    LnvToastDesc td = lnv_toast_desc_default();
    LNV_UNUSED(ev);
    if (st == NULL || st->pro_toast.id == 0u) return;
    td.severity = LNV_TOAST_SUCCESS;
    td.message_utf8 = "Inspector synced.";
    td.duration_ms = 0u;
    td.dismissible = true;
    (void)lnv_toast_host_push(ui, st->pro_toast, &td, NULL);
}

static void gal_cleanup_pro_widgets(LnvGalleryState *st)
{
    if (st == NULL || st->ui == NULL) return;
    if (st->pro_tree.id != 0u) {
        (void)lnv_tree_view_set_model(st->ui, st->pro_tree, NULL);
        st->pro_tree.id = 0u;
    }
    if (st->pro_table.id != 0u) {
        (void)lnv_table_view_set_model(st->ui, st->pro_table, NULL);
        st->pro_table.id = 0u;
    }
    if (st->pro_pgrid.id != 0u) {
        (void)lnv_property_grid_set_source(st->ui, st->pro_pgrid, NULL);
        st->pro_pgrid.id = 0u;
    }
    st->pro_spin.id = 0u;
    st->pro_combo.id = 0u;
    st->pro_textarea.id = 0u;
    st->pro_toast.id = 0u;
}

static void gal_build_pro_widgets_page(LnvGalleryState *st, LnvNode parent)
{
    LnvUi *ui = st->ui;
    LnvNode top_row = {0u}, mid_row = {0u}, bot_row = {0u};
    LnvNode btn_toast = {0u};

    /* Row 1: SpinBox + ComboBox + Toast action button. */
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &top_row) == LNV_OK) {
        (void)lnv_node_set_float(ui, top_row, LNV_PROP_GAP, 8.0f);
        (void)lnv_node_set_enum(ui, top_row, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);

        if (lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &st->pro_spin) == LNV_OK) {
            (void)lnv_node_set_length(ui, st->pro_spin, LNV_PROP_WIDTH, lnv_length_dp(96.0f));
            (void)lnv_node_set_length(ui, st->pro_spin, LNV_PROP_HEIGHT, lnv_length_dp(28.0f));
            (void)lnv_node_set_string(ui, st->pro_spin, LNV_PROP_ACCESSIBLE_NAME, "Line width");
            (void)lnv_spin_box_set_range(ui, st->pro_spin, 0.5, 4.0, 0.25, 2);
            (void)lnv_spin_box_set_value(ui, st->pro_spin, 1.5);
            (void)lnv_node_append(ui, top_row, st->pro_spin);
        }
        if (lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &st->pro_combo) == LNV_OK) {
            static const char *const k_backends[4] = {"D3D12", "Vulkan", "Metal", "D3D11"};
            (void)lnv_node_set_length(ui, st->pro_combo, LNV_PROP_WIDTH, lnv_length_dp(116.0f));
            (void)lnv_node_set_length(ui, st->pro_combo, LNV_PROP_HEIGHT, lnv_length_dp(28.0f));
            (void)lnv_combo_box_set_items(ui, st->pro_combo, k_backends, 4u);
            (void)lnv_node_set_string(ui, st->pro_combo, LNV_PROP_ACCESSIBLE_NAME, "Graphics backend");
            (void)lnv_node_set_int(ui, st->pro_combo, LNV_PROP_SELECTED_INDEX, 1);
            (void)lnv_node_append(ui, top_row, st->pro_combo);
        }
        if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_toast) == LNV_OK) {
            (void)lnv_node_set_string(ui, btn_toast, LNV_PROP_TEXT, "Notify");
            (void)lnv_node_set_enum(ui, btn_toast, LNV_PROP_VARIANT, 0u);
            (void)lnv_node_on(ui, btn_toast, LNV_UI_EVENT_CLICK, 0u, gal_on_pro_toast_click, st, NULL);
            (void)lnv_node_append(ui, top_row, btn_toast);
        }
        (void)lnv_node_append(ui, parent, top_row);
    }

    /* Row 2: TreeView + sortable TableView + grouped PropertyGrid (IDE inspector triptych). */
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &mid_row) == LNV_OK) {
        (void)lnv_node_set_float(ui, mid_row, LNV_PROP_GAP, 6.0f);

        if (lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &st->pro_tree) == LNV_OK) {
            LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
            (void)lnv_node_set_length(ui, st->pro_tree, LNV_PROP_WIDTH, lnv_length_dp(104.0f));
            (void)lnv_node_set_length(ui, st->pro_tree, LNV_PROP_HEIGHT, lnv_length_dp(192.0f));
            (void)lnv_node_set_float(ui, st->pro_tree, LNV_PROP_ITEM_EXTENT, 24.0f);
            (void)lnv_node_set_float(ui, st->pro_tree, LNV_PROP_INDENT, 14.0f);
            st->pro_tree_model.base.vtbl = &g_gal_pro_tree_vtbl;
            tdel.create_item = gal_pro_tree_create_item;
            tdel.bind_item = gal_pro_tree_bind_item;
            (void)lnv_tree_view_set_delegate(ui, st->pro_tree, &tdel);
            (void)lnv_tree_view_set_model(ui, st->pro_tree, &st->pro_tree_model.base);
            (void)lnv_tree_view_expand(ui, st->pro_tree, 1ull);
            (void)lnv_tree_view_select_node(ui, st->pro_tree, 11ull, true);
            (void)lnv_node_append(ui, mid_row, st->pro_tree);
        }

        if (lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &st->pro_table) == LNV_OK) {
            LnvTableColumnDesc cols[2];
            LnvTableCellDelegate cdel = lnv_table_cell_delegate_default();
            (void)lnv_node_set_length(ui, st->pro_table, LNV_PROP_WIDTH, lnv_length_dp(134.0f));
            (void)lnv_node_set_length(ui, st->pro_table, LNV_PROP_HEIGHT, lnv_length_dp(192.0f));
            (void)lnv_node_set_float(ui, st->pro_table, LNV_PROP_ROW_HEIGHT, 24.0f);
            (void)lnv_node_set_float(ui, st->pro_table, LNV_PROP_HEADER_HEIGHT, 26.0f);
            cols[0] = lnv_table_column_desc_default();
            cols[0].column_id = 1u;
            cols[0].title_utf8 = "Symbol";
            cols[0].width_dip = 72.0f;
            cols[0].sortable = true;
            cols[1] = lnv_table_column_desc_default();
            cols[1].column_id = 2u;
            cols[1].title_utf8 = "Size";
            cols[1].width_dip = 60.0f;
            cols[1].align = LNV_TEXT_ALIGN_END;
            cols[1].sortable = true;
            (void)lnv_table_view_set_columns(ui, st->pro_table, cols, 2u);
            st->pro_table_model.base.vtbl = &g_gal_pro_tbl_vtbl;
            gal_pro_tbl_sort(&st->pro_table_model, 2u, LNV_SORT_DESC);
            cdel.create_cell = gal_pro_tbl_create_cell;
            cdel.bind_cell = gal_pro_tbl_bind_cell;
            (void)lnv_table_view_set_delegate(ui, st->pro_table, &cdel);
            (void)lnv_table_view_set_model(ui, st->pro_table, &st->pro_table_model.base);
            (void)lnv_node_on(ui, st->pro_table, LNV_UI_EVENT_SORT_REQUEST, 0u, gal_on_pro_table_sort_request, st, NULL);
            (void)lnv_table_view_request_sort(ui, st->pro_table, 2u, LNV_SORT_DESC, NULL);
            (void)lnv_table_view_set_selected_row(ui, st->pro_table, 1u, true);
            (void)lnv_node_append(ui, mid_row, st->pro_table);
        }

        if (lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &st->pro_pgrid) == LNV_OK) {
            (void)lnv_node_set_length(ui, st->pro_pgrid, LNV_PROP_WIDTH, lnv_length_dp(212.0f));
            (void)lnv_node_set_length(ui, st->pro_pgrid, LNV_PROP_HEIGHT, lnv_length_dp(192.0f));
            (void)lnv_node_set_float(ui, st->pro_pgrid, LNV_PROP_FONT_SIZE, 12.0f);
            (void)lnv_node_set_float(ui, st->pro_pgrid, LNV_PROP_ROW_HEIGHT, 24.0f);
            (void)lnv_node_set_bool(ui, st->pro_pgrid, LNV_PROP_SHOW_DESCRIPTIONS, true);
            st->pro_prop_src.base.vtbl = &g_gal_pro_prop_vtbl;
            st->pro_prop_src.split_ratio = 0.15f;
            st->pro_prop_src.border_dip = 1.0f;
            st->pro_prop_src.accent_col = lnv_color8(47u, 111u, 235u, 255u);
            st->pro_prop_src.snap_grid = true;
            (void)lnv_property_grid_set_source(ui, st->pro_pgrid, &st->pro_prop_src.base);
            (void)lnv_node_append(ui, mid_row, st->pro_pgrid);
        }
        (void)lnv_node_append(ui, parent, mid_row);
    }

    /* Row 3: Multi-line TextArea + elevated ToastHost. */
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &bot_row) == LNV_OK) {
        (void)lnv_node_set_float(ui, bot_row, LNV_PROP_GAP, 8.0f);
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &st->pro_textarea) == LNV_OK) {
            LnvTextRange sel = {27u, 47u};
            (void)lnv_node_set_length(ui, st->pro_textarea, LNV_PROP_WIDTH, lnv_length_dp(248.0f));
            (void)lnv_node_set_string(ui, st->pro_textarea, LNV_PROP_ACCESSIBLE_NAME, "Source text");
            (void)lnv_node_set_length(ui, st->pro_textarea, LNV_PROP_HEIGHT, lnv_length_dp(72.0f));
            (void)lnv_node_set_string(ui, st->pro_textarea, LNV_PROP_FONT_FAMILY, "monospace");
            (void)lnv_node_set_enum(ui, st->pro_textarea, LNV_PROP_DIRECTION, 1u); /* LTR code editor content */
            (void)lnv_node_set_float(ui, st->pro_textarea, LNV_PROP_FONT_SIZE, 12.0f);
            (void)lnv_node_set_string(ui, st->pro_textarea, LNV_PROP_TEXT,
                                      "// Inspector notes\nratio = clamp(v, 0.05, 0.95);\nreconcile_layout(ui);");
            (void)lnv_text_area_set_selection(ui, st->pro_textarea, sel);
            (void)lnv_node_append(ui, bot_row, st->pro_textarea);
        }
        if (lnv_node_create(ui, LNV_WIDGET_TOAST, &st->pro_toast) == LNV_OK) {
            LnvToastDesc td = lnv_toast_desc_default();
            (void)lnv_node_set_length(ui, st->pro_toast, LNV_PROP_WIDTH, lnv_length_dp(204.0f));
            (void)lnv_node_set_length(ui, st->pro_toast, LNV_PROP_HEIGHT, lnv_length_dp(72.0f));
            td.severity = LNV_TOAST_SUCCESS;
            td.message_utf8 = "Layout saved.";
            td.duration_ms = 0u;
            td.dismissible = true;
            (void)lnv_toast_host_push(ui, st->pro_toast, &td, NULL);
            (void)lnv_node_append(ui, bot_row, st->pro_toast);
        }
        (void)lnv_node_append(ui, parent, bot_row);
    }
}

/* ==== Page 12: Workbench & Document Tabs (T5-WB-06, public API only) ========================= */

static void gal_wb_sync_state(LnvGalleryState *st, const char *note)
{
    char act[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    char title[LNV_DOCK_MAX_TITLE_BYTES + 1u];
    size_t act_len = 0u, title_len = 0u;
    bool pinned = false, dirty = false;
    char status[320];
    if (st == NULL || st->ui == NULL || st->wb_dock.id == 0u) return;
    if (lnv_dock_space_active_panel(st->ui, st->wb_dock, act, sizeof(act), &act_len) == LNV_OK && act_len > 0u) {
        const char *label = act;
        if (lnv_dock_space_panel_title(st->ui, st->wb_dock, act, title, sizeof(title), &title_len) == LNV_OK &&
            title_len > 0u) {
            label = title;
        }
        (void)lnv_dock_space_is_panel_pinned(st->ui, st->wb_dock, act, &pinned);
        (void)lnv_dock_space_is_panel_dirty(st->ui, st->wb_dock, act, &dirty);
        if (st->wb_cmds[1].id != 0u) (void)lnv_ui_command_set_checked(st->ui, st->wb_cmds[1], pinned);
        if (st->wb_cmds[2].id != 0u) (void)lnv_ui_command_set_checked(st->ui, st->wb_cmds[2], dirty);
        if (st->wb_cmds[3].id != 0u) (void)lnv_ui_command_set_enabled(st->ui, st->wb_cmds[3], dirty);
        if (st->wb_cmds[4].id != 0u) (void)lnv_ui_command_set_enabled(st->ui, st->wb_cmds[4], !pinned);
        if (note != NULL) {
            (void)snprintf(status, sizeof(status), "%s — %s%s%s", note, label,
                           pinned ? " [pinned]" : "", dirty ? " [modified]" : "");
        } else {
            (void)snprintf(status, sizeof(status), "Active: %s%s%s", label,
                           pinned ? " [pinned]" : "", dirty ? " [modified]" : "");
        }
    } else {
        if (st->wb_cmds[1].id != 0u) (void)lnv_ui_command_set_checked(st->ui, st->wb_cmds[1], false);
        if (st->wb_cmds[2].id != 0u) (void)lnv_ui_command_set_checked(st->ui, st->wb_cmds[2], false);
        if (st->wb_cmds[3].id != 0u) (void)lnv_ui_command_set_enabled(st->ui, st->wb_cmds[3], false);
        if (st->wb_cmds[4].id != 0u) (void)lnv_ui_command_set_enabled(st->ui, st->wb_cmds[4], false);
        (void)snprintf(status, sizeof(status), "%s", note != NULL ? note : "No open documents");
    }
    if (st->wb_status_bar.id != 0u) {
        (void)lnv_status_bar_set_text(st->ui, st->wb_status_bar, "doc", status);
    }
}

static LnvNode gal_wb_make_doc_body(LnvUi *ui, const char *heading, const char *body_text)
{
    LnvNode box = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &box) != LNV_OK) return box;
    (void)lnv_node_set_float(ui, box, LNV_PROP_GAP, 6.0f);
    gal_set_padding(ui, box, 10.0f, 8.0f, 10.0f, 8.0f);
    (void)lnv_node_append(ui, box, gal_make_text(ui, heading, 13.0f));
    {
        LnvNode ta = {0u};
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK) {
            (void)lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
            (void)lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(140.0f));
            (void)lnv_node_set_string(ui, ta, LNV_PROP_ACCESSIBLE_NAME, heading);
            (void)lnv_node_set_string(ui, ta, LNV_PROP_FONT_FAMILY, "monospace");
            (void)lnv_node_set_enum(ui, ta, LNV_PROP_DIRECTION, 1u);
            (void)lnv_node_set_float(ui, ta, LNV_PROP_FONT_SIZE, 12.0f);
            (void)lnv_node_set_string(ui, ta, LNV_PROP_TEXT, body_text);
            (void)lnv_node_append(ui, box, ta);
        }
    }
    return box;
}

static void gal_wb_cmd_new(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    uint32_t count = 0u;
    char pid[32], title[48], body[128];
    LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
    LnvNode content;
    LNV_UNUSED(cmd);
    if (st == NULL || st->wb_dock.id == 0u) return;
    if (lnv_dock_space_panel_count(ui, st->wb_dock, &count) == LNV_OK && count >= 12u) {
        gal_wb_sync_state(st, "Tab limit reached");
        return;
    }
    st->wb_doc_seq++;
    (void)snprintf(pid, sizeof(pid), "untitled_%u", st->wb_doc_seq);
    (void)snprintf(title, sizeof(title), "untitled-%u.txt", st->wb_doc_seq);
    (void)snprintf(body, sizeof(body), "// New scratch document #%u\n// Use Ctrl+Tab for MRU switching.\n",
                   st->wb_doc_seq);
    content = gal_wb_make_doc_body(ui, title, body);
    if (content.id == 0u) return;
    pd.panel_id = pid;
    pd.title_utf8 = title;
    pd.icon_name = "type";
    pd.content = content;
    pd.closable = true;
    pd.floatable = false;
    pd.dirty = true;
    if (lnv_dock_space_add_panel(ui, st->wb_dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f) != LNV_OK) {
        (void)lnv_node_destroy(ui, content);
        return;
    }
    (void)lnv_dock_space_activate_panel(ui, st->wb_dock, pid);
    gal_wb_sync_state(st, "Created");
}

static void gal_wb_cmd_toggle_pin(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    char act[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    size_t len = 0u;
    bool pinned = false;
    LNV_UNUSED(cmd);
    if (st == NULL || st->wb_dock.id == 0u) return;
    if (lnv_dock_space_active_panel(ui, st->wb_dock, act, sizeof(act), &len) == LNV_OK && len > 0u) {
        if (lnv_dock_space_is_panel_pinned(ui, st->wb_dock, act, &pinned) == LNV_OK) {
            (void)lnv_dock_space_set_panel_pinned(ui, st->wb_dock, act, !pinned);
            gal_wb_sync_state(st, !pinned ? "Pinned" : "Unpinned");
        }
    }
}

static void gal_wb_cmd_toggle_dirty(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    char act[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    size_t len = 0u;
    bool dirty = false;
    LNV_UNUSED(cmd);
    if (st == NULL || st->wb_dock.id == 0u) return;
    if (lnv_dock_space_active_panel(ui, st->wb_dock, act, sizeof(act), &len) == LNV_OK && len > 0u) {
        if (lnv_dock_space_is_panel_dirty(ui, st->wb_dock, act, &dirty) == LNV_OK) {
            (void)lnv_dock_space_set_panel_dirty(ui, st->wb_dock, act, !dirty);
            gal_wb_sync_state(st, !dirty ? "Marked modified" : "Marked clean");
        }
    }
}

static void gal_wb_cmd_save(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    char act[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    size_t len = 0u;
    LNV_UNUSED(cmd);
    if (st == NULL || st->wb_dock.id == 0u) return;
    if (lnv_dock_space_active_panel(ui, st->wb_dock, act, sizeof(act), &len) == LNV_OK && len > 0u) {
        (void)lnv_dock_space_set_panel_dirty(ui, st->wb_dock, act, false);
        gal_wb_sync_state(st, "Saved");
    }
}

static void gal_wb_cmd_close(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    char act[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    size_t len = 0u;
    bool pinned = false;
    LNV_UNUSED(cmd);
    if (st == NULL || st->wb_dock.id == 0u) return;
    if (lnv_dock_space_active_panel(ui, st->wb_dock, act, sizeof(act), &len) == LNV_OK && len > 0u) {
        if (lnv_dock_space_is_panel_pinned(ui, st->wb_dock, act, &pinned) == LNV_OK && !pinned) {
            (void)lnv_dock_space_remove_panel(ui, st->wb_dock, act);
            gal_wb_sync_state(st, "Closed");
        }
    }
}

static void gal_wb_on_active_panel(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    gal_wb_sync_state((LnvGalleryState *)user, NULL);
}

static void gal_wb_on_close_request(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    const LnvDockEventArgs *args = (const LnvDockEventArgs *)ev->args;
    bool pinned = false;
    if (st == NULL || args == NULL || args->panel_id == NULL) return;
    if (lnv_dock_space_is_panel_pinned(ui, st->wb_dock, args->panel_id, &pinned) == LNV_OK && !pinned) {
        (void)lnv_dock_space_remove_panel(ui, st->wb_dock, args->panel_id);
        gal_wb_sync_state(st, "Closed");
    }
}

static void gal_cleanup_workbench(LnvGalleryState *st)
{
    unsigned i;
    if (st == NULL) return;
    if (st->wb_menu_model != NULL) {
        lnv_menu_model_destroy(st->wb_menu_model);
        st->wb_menu_model = NULL;
    }
    if (st->ui != NULL) {
        for (i = 0u; i < 5u; ++i) {
            if (st->wb_cmds[i].id != 0u) {
                lnv_ui_command_destroy(st->ui, st->wb_cmds[i]);
                st->wb_cmds[i].id = 0u;
            }
        }
    }
    st->wb_menu_bar.id = 0u;
    st->wb_tool_bar.id = 0u;
    st->wb_dock.id = 0u;
    st->wb_status_bar.id = 0u;
    st->wb_doc_seq = 0u;
}

static void gal_build_workbench_page(LnvGalleryState *st, LnvNode parent)
{
    LnvUi *ui = st->ui;
    LnvNode shell = {0u}, col = {0u};
    LnvCommandDesc cd;
    LnvMenuModelItem file_items[4], tabs_items[2], top_menus[2];
    LnvToolBarItemDesc tb_items[7];
    LnvStatusSectionDesc sb_secs[3];

    /* 1. Register workbench commands (cleaned up in gal_cleanup_workbench). */
    cd = lnv_command_desc_default();
    cd.name = "wb.new_doc";
    cd.label = "&New Tab";
    cd.icon_name = "plus";
    cd.category = "File";
    cd.execute = gal_wb_cmd_new;
    cd.user = st;
    (void)lnv_ui_command_create(ui, &cd, &st->wb_cmds[0]);

    cd = lnv_command_desc_default();
    cd.name = "wb.toggle_pin";
    cd.label = "&Pin Tab";
    cd.icon_name = "pin";
    cd.category = "Tabs";
    cd.checkable = true;
    cd.execute = gal_wb_cmd_toggle_pin;
    cd.user = st;
    (void)lnv_ui_command_create(ui, &cd, &st->wb_cmds[1]);

    cd = lnv_command_desc_default();
    cd.name = "wb.toggle_dirty";
    cd.label = "&Modified";
    cd.icon_name = "info";
    cd.category = "Tabs";
    cd.checkable = true;
    cd.execute = gal_wb_cmd_toggle_dirty;
    cd.user = st;
    (void)lnv_ui_command_create(ui, &cd, &st->wb_cmds[2]);

    cd = lnv_command_desc_default();
    cd.name = "wb.save_doc";
    cd.label = "&Save";
    cd.icon_name = "check";
    cd.category = "File";
    cd.execute = gal_wb_cmd_save;
    cd.user = st;
    (void)lnv_ui_command_create(ui, &cd, &st->wb_cmds[3]);

    cd = lnv_command_desc_default();
    cd.name = "wb.close_doc";
    cd.label = "&Close Tab";
    cd.icon_name = "close";
    cd.category = "File";
    cd.execute = gal_wb_cmd_close;
    cd.user = st;
    (void)lnv_ui_command_create(ui, &cd, &st->wb_cmds[4]);

    /* 2. Build bordered Workbench shell: MenuBar -> ToolBar -> DockSpace -> StatusBar. */
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &shell) != LNV_OK) return;
    gal_set_border(ui, shell, lnv_color8(148u, 163u, 184u, 110u), 1.0f, 6.0f);
    (void)lnv_node_set_length(ui, shell, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) != LNV_OK) {
        (void)lnv_node_destroy(ui, shell);
        return;
    }
    (void)lnv_node_set_length(ui, col, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));

    /* MenuBar */
    {
        unsigned i;
        for (i = 0u; i < 4u; ++i) file_items[i] = lnv_menu_model_item_default();
        file_items[0].command_name = "wb.new_doc";
        file_items[1].command_name = "wb.save_doc";
        file_items[2].kind = LNV_MENU_MODEL_SEPARATOR;
        file_items[3].command_name = "wb.close_doc";

        for (i = 0u; i < 2u; ++i) tabs_items[i] = lnv_menu_model_item_default();
        tabs_items[0].command_name = "wb.toggle_pin";
        tabs_items[1].command_name = "wb.toggle_dirty";

        for (i = 0u; i < 2u; ++i) top_menus[i] = lnv_menu_model_item_default();
        top_menus[0].kind = LNV_MENU_MODEL_SUBMENU;
        top_menus[0].label_utf8 = "&File";
        top_menus[0].children = file_items;
        top_menus[0].child_count = 4u;
        top_menus[1].kind = LNV_MENU_MODEL_SUBMENU;
        top_menus[1].label_utf8 = "&Tabs";
        top_menus[1].children = tabs_items;
        top_menus[1].child_count = 2u;
    }

    if (lnv_menu_model_create(st->ctx, top_menus, 2u, &st->wb_menu_model) == LNV_OK &&
        lnv_node_create(ui, LNV_WIDGET_MENU_BAR, &st->wb_menu_bar) == LNV_OK) {
        (void)lnv_node_set_bool(ui, st->wb_menu_bar, LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU, false);
        (void)lnv_menu_bar_set_model(ui, st->wb_menu_bar, st->wb_menu_model);
        (void)lnv_node_append(ui, col, st->wb_menu_bar);
    }

    /* ToolBar */
    if (lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &st->wb_tool_bar) == LNV_OK) {
        unsigned i;
        for (i = 0u; i < 7u; ++i) tb_items[i] = lnv_tool_bar_item_desc_default();
        tb_items[0].command_name = "wb.new_doc";
        tb_items[1].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
        tb_items[2].command_name = "wb.toggle_pin";
        tb_items[3].command_name = "wb.toggle_dirty";
        tb_items[4].command_name = "wb.save_doc";
        tb_items[5].kind = LNV_TOOLBAR_ITEM_SPACER;
        tb_items[6].command_name = "wb.close_doc";
        (void)lnv_node_set_enum(ui, st->wb_tool_bar, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE);
        (void)lnv_tool_bar_set_items(ui, st->wb_tool_bar, tb_items, 7u);
        (void)lnv_node_append(ui, col, st->wb_tool_bar);
    }

    /* DockSpace with pinned, dirty, and normal document tabs + right-side Outline split */
    if (lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &st->wb_dock) == LNV_OK) {
        static const struct {
            const char *id;
            const char *title;
            const char *icon;
            const char *body;
            bool pinned;
            bool dirty;
            LnvDockDropZone zone;
            const char *anchor;
        } k_docs[5] = {
            {"readme", "README.md", "info",
             "# Lunivect Workbench\nPinned clean document: cannot be closed by click, middle-click, or Ctrl+W.",
             true, false, LNV_DOCK_DROP_CENTER, NULL},
            {"main_c", "main.c", "code",
             "int main(void) {\n    /* Pinned + modified: shows pin icon and inline dirty dot. */\n    return 0;\n}",
             true, true, LNV_DOCK_DROP_CENTER, "readme"},
            {"styles_lnvl", "styles.lnvl", "palette",
             "TabView { tabSwitchMode = \"mru\"; }\n// Unpinned + modified: dot swaps to close icon on hover/focus.",
             false, true, LNV_DOCK_DROP_CENTER, "readme"},
            {"notes_md", "notes.md", "type",
             "Hold Ctrl+Tab (150ms) to open the MRU switcher popup across all panels.",
             false, false, LNV_DOCK_DROP_CENTER, "readme"},
            {"outline", "Outline", "list",
             "Symbols:\n  main()\n  gal_build_workbench_page()\n  lnv_dock_space_set_panel_pinned()",
             false, false, LNV_DOCK_DROP_RIGHT, "readme"},
        };
        unsigned i;
        (void)lnv_node_set_length(ui, st->wb_dock, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
        (void)lnv_node_set_length(ui, st->wb_dock, LNV_PROP_HEIGHT, lnv_length_dp(236.0f));
        (void)lnv_node_set_bool(ui, st->wb_dock, LNV_PROP_ALLOW_FLOATING, false);
        for (i = 0u; i < 5u; ++i) {
            LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
            LnvNode content = gal_wb_make_doc_body(ui, k_docs[i].title, k_docs[i].body);
            if (content.id == 0u) continue;
            pd.panel_id = k_docs[i].id;
            pd.title_utf8 = k_docs[i].title;
            pd.icon_name = k_docs[i].icon;
            pd.content = content;
            pd.closable = true;
            pd.floatable = false;
            pd.pinned = k_docs[i].pinned;
            pd.dirty = k_docs[i].dirty;
            if (lnv_dock_space_add_panel(ui, st->wb_dock, &pd, k_docs[i].anchor, k_docs[i].zone, 0.28f) != LNV_OK) {
                (void)lnv_node_destroy(ui, content);
            }
        }
        (void)lnv_dock_space_activate_panel(ui, st->wb_dock, "main_c");
        (void)lnv_node_on(ui, st->wb_dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u, gal_wb_on_active_panel, st, NULL);
        (void)lnv_node_on(ui, st->wb_dock, LNV_UI_EVENT_PANEL_CLOSE, 0u, gal_wb_on_close_request, st, NULL);
        (void)lnv_node_append(ui, col, st->wb_dock);
    }

    /* StatusBar */
    if (lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &st->wb_status_bar) == LNV_OK) {
        unsigned i;
        for (i = 0u; i < 3u; ++i) sb_secs[i] = lnv_status_section_desc_default();
        sb_secs[0].section_id = "doc";
        sb_secs[0].text_utf8 = "Active: main.c";
        sb_secs[0].flex = 1.0f;
        sb_secs[0].priority = 10;

        sb_secs[1].section_id = "hint";
        sb_secs[1].align = LNV_STATUS_ALIGN_END;
        sb_secs[1].text_utf8 = "Ctrl+Tab: MRU Switch";
        sb_secs[1].priority = 5;

        sb_secs[2].section_id = "enc";
        sb_secs[2].align = LNV_STATUS_ALIGN_END;
        sb_secs[2].text_utf8 = "UTF-8  LF";
        sb_secs[2].priority = 2;

        (void)lnv_status_bar_set_sections(ui, st->wb_status_bar, sb_secs, 3u);
        (void)lnv_node_append(ui, col, st->wb_status_bar);
    }

    (void)lnv_node_append(ui, shell, col);
    (void)lnv_node_append(ui, parent, shell);
    gal_wb_sync_state(st, NULL);
}

/* ==== Page 11: Enter, Exit, Move & Shared Element Motion (RFC-0046) ========================== */

static void gal_cleanup_motion(LnvGalleryState *st)
{
    unsigned i;
    if (st == NULL || st->ui == NULL) return;
    if (st->mot_dialog.id != 0u) {
        (void)lnv_ui_close_popup(st->ui, st->mot_dialog);
        (void)lnv_node_destroy(st->ui, st->mot_dialog);
        st->mot_dialog.id = 0u;
    }
    st->mot_task_list.id = 0u;
    st->mot_add_btn.id = 0u;
    st->mot_reorder_btn.id = 0u;
    st->mot_remove_btn.id = 0u;
    st->mot_dialog_btn.id = 0u;
    st->mot_cover_host.id = 0u;
    st->mot_cover_toggle_btn.id = 0u;
    st->mot_play_btn.id = st->mot_fail_btn.id = st->mot_state_text.id = st->mot_track.id = 0u;
    st->mot_dragging = false;
    for (i = 0u; i < 3u; ++i) {
        st->mot_tab_btns[i].id = 0u;
        st->mot_tab_lines[i].id = 0u;
    }
}

static void gal_mot_add_task_row(LnvGalleryState *st, const char *label)
{
    LnvUi *ui = st->ui;
    LnvNode card = {0u};
    LnvValue vf_in = lnv_value_flags(0x03u);   /* fade | up */
    LnvValue vf_out = lnv_value_flags(0x05u);  /* fade | down */
    LnvValue vm = lnv_value_bool(true);
    if (st->mot_task_list.id == 0u || lnv_node_create(ui, LNV_WIDGET_PANEL, &card) != LNV_OK) return;
    gal_set_padding(ui, card, 10.0f, 6.0f, 10.0f, 6.0f);
    (void)lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(240.0f));
    (void)lnv_node_set(ui, card, LNV_PROP_ENTER_MOTION, &vf_in);
    (void)lnv_node_set(ui, card, LNV_PROP_EXIT_MOTION, &vf_out);
    (void)lnv_node_set(ui, card, LNV_PROP_MOVE_MOTION, &vm);
    (void)lnv_node_append(ui, card, gal_make_text(ui, label, 12.0f));
    (void)lnv_node_append(ui, st->mot_task_list, card);
}

static void gal_mot_rebuild_cover(LnvGalleryState *st)
{
    LnvUi *ui = st->ui;
    LnvNode ch, card = {0u}, art = {0u}, body = {0u};
    LnvColor8 accent = (st->accent_color.a != 0u) ? st->accent_color : lnv_color8(47u, 111u, 235u, 255u);
    if (st->mot_cover_host.id == 0u) return;
    while ((ch = lnv_node_first_child(ui, st->mot_cover_host)).id != 0u) {
        (void)lnv_node_destroy(ui, ch);
    }
    if (lnv_node_create(ui, st->mot_detail_open ? LNV_WIDGET_COLUMN : LNV_WIDGET_ROW, &card) != LNV_OK) return;
    (void)lnv_node_set_float(ui, card, LNV_PROP_GAP, 10.0f);
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &art) == LNV_OK) {
        (void)lnv_node_set_length(ui, art, LNV_PROP_WIDTH, lnv_length_dp(st->mot_detail_open ? 180.0f : 56.0f));
        (void)lnv_node_set_length(ui, art, LNV_PROP_HEIGHT, lnv_length_dp(st->mot_detail_open ? 100.0f : 56.0f));
        gal_set_bg(ui, art, accent);
        (void)lnv_node_set_string(ui, art, LNV_PROP_MOTION_ID, "gal-cover");
        (void)lnv_node_append(ui, art, gal_make_text(ui, "Cover", 12.0f));
        (void)lnv_node_append(ui, card, art);
    }
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &body) == LNV_OK) {
        (void)lnv_node_set_float(ui, body, LNV_PROP_GAP, 4.0f);
        (void)lnv_node_append(ui, body, gal_make_text(ui, st->mot_detail_open ? "Detail View" : "Compact Card", 13.0f));
        (void)lnv_node_append(ui, body, gal_make_text(ui, "Same motionId flies & scales smoothly.", 11.0f));
        (void)lnv_node_append(ui, card, body);
    }
    (void)lnv_node_append(ui, st->mot_cover_host, card);
}

static LnvNode gal_make_mot_btn(LnvUi *ui, const char *label, uint32_t variant)
{
    LnvNode b = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
        (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, label);
        (void)lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, variant);
    }
    return b;
}

static void gal_on_mot_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    LnvNode target = ev != NULL ? ev->target : (LnvNode){0u};
    unsigned i;
    if (st == NULL || ui == NULL) return;
    if (target.id == st->mot_add_btn.id) {
        char buf[32];
        st->mot_next_task_id++;
        (void)snprintf(buf, sizeof(buf), "Task #%u", (unsigned)st->mot_next_task_id);
        gal_mot_add_task_row(st, buf);
    } else if (target.id == st->mot_reorder_btn.id && st->mot_task_list.id != 0u) {
        LnvNode first = lnv_node_first_child(ui, st->mot_task_list);
        if (first.id != 0u && lnv_node_next_sibling(ui, first).id != 0u) {
            (void)lnv_node_detach(ui, first);
            (void)lnv_node_append(ui, st->mot_task_list, first);
        }
    } else if (target.id == st->mot_remove_btn.id && st->mot_task_list.id != 0u) {
        LnvNode last = lnv_node_last_child(ui, st->mot_task_list);
        if (last.id != 0u) (void)lnv_node_destroy(ui, last);
    } else if (target.id == st->mot_dialog_btn.id) {
        if (st->mot_dialog.id != 0u) {
            (void)lnv_ui_close_popup(ui, st->mot_dialog);
            (void)lnv_node_destroy(ui, st->mot_dialog);
            st->mot_dialog.id = 0u;
        }
        if (lnv_node_create(ui, LNV_WIDGET_DIALOG, &st->mot_dialog) == LNV_OK) {
            LnvPopupDesc pd = lnv_popup_desc_default();
            LnvValue vfs = lnv_value_flags(0x21u); /* fade | scale */
            (void)lnv_node_set_string(ui, st->mot_dialog, LNV_PROP_TITLE, "Motion Dialog");
            (void)lnv_node_set(ui, st->mot_dialog, LNV_PROP_ENTER_MOTION, &vfs);
            (void)lnv_node_set(ui, st->mot_dialog, LNV_PROP_EXIT_MOTION, &vfs);
            (void)lnv_node_set_length(ui, st->mot_dialog, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
            (void)lnv_node_append(ui, st->mot_dialog, gal_make_text(ui, "Scale + fade dialog with scrim.", 12.0f));
            pd.content = st->mot_dialog;
            pd.placement = LNV_POPUP_CENTER;
            pd.flags = LNV_POPUP_SCRIM | LNV_POPUP_MODAL | LNV_POPUP_LIGHT_DISMISS;
            (void)lnv_ui_open_popup(ui, &pd);
        }
    } else if (target.id == st->mot_cover_toggle_btn.id) {
        st->mot_detail_open = !st->mot_detail_open;
        gal_mot_rebuild_cover(st);
    } else {
        for (i = 0u; i < 3u; ++i) {
            if (target.id == st->mot_tab_btns[i].id) {
                unsigned k;
                st->mot_active_tab = i;
                for (k = 0u; k < 3u; ++k) {
                    if (st->mot_tab_lines[k].id != 0u) {
                        (void)lnv_node_set_enum(ui, st->mot_tab_lines[k], LNV_PROP_VISIBILITY, (k == i) ? 0u : 2u);
                    }
                }
                break;
            }
        }
    }
}

/* ---- State machines (T6-PAR-10, RFC-0058) ---- */

static LnvResult gal_mot_icon(LnvUi *ui, const char *name, const LnvPathVerb *verbs, uint32_t verb_count, const LnvVec2 *points, uint32_t point_count,
                              float stroke)
{
    LnvPathData path;
    LnvIconDesc d;
    memset(&d, 0, sizeof(d));
    path.verbs = verbs;
    path.verb_count = verb_count;
    path.points = points;
    path.point_count = point_count;
    d.size = (uint32_t)sizeof(d);
    d.kind = LNV_ICON_VECTOR;
    d.flags = stroke > 0.0f ? LNV_ICON_FLAG_STROKE : 0u;
    d.path = &path;
    d.viewbox_width = d.viewbox_height = 24.0f;
    d.stroke_width = stroke;
    return lnv_ui_icon_register(ui, name, &d);
}

static LnvResult gal_mot_icons(LnvUi *ui)
{
    static const LnvPathVerb play_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 play_p[] = {{7.0f, 4.5f}, {20.0f, 12.0f}, {7.0f, 19.5f}};
    static const LnvPathVerb pause_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
    static const LnvVec2 pause_p[] = {{8.5f, 6.0f}, {8.5f, 18.0f}, {15.5f, 6.0f}, {15.5f, 18.0f}};
    /* three quarters of a circle */
    static const LnvPathVerb ring_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO};
    static const LnvVec2 ring_p[] = {{12.0f, 3.0f}, {16.97f, 3.0f}, {21.0f, 7.03f}, {21.0f, 12.0f}, {21.0f, 16.97f},
                                     {16.97f, 21.0f}, {12.0f, 21.0f}, {7.03f, 21.0f}, {3.0f, 16.97f}, {3.0f, 12.0f}};
    LnvResult r = gal_mot_icon(ui, "gal-play", play_v, 4u, play_p, 3u, 0.0f);
    if (r == LNV_OK) r = gal_mot_icon(ui, "gal-pause", pause_v, 4u, pause_p, 4u, 3.0f);
    if (r == LNV_OK) r = gal_mot_icon(ui, "gal-ring", ring_v, 4u, ring_p, 10u, 2.5f);
    return r;
}

/* Paused, loading for 900 ms, playing, or failed: what each looks like, and what leads from one to the other. */
static LnvResult gal_mot_play_machine(LnvUi *ui, LnvNode node)
{
    const LnvValue one = lnv_value_float(1.0f);
    const LnvMachineSetter paused[] = {{"go", "opacity", one, NULL}, {"go", "scale", one, NULL}};
    const LnvMachineSetter playing[] = {{"pause", "opacity", one, NULL}, {"pause", "scale", one, NULL}};
    const LnvMachineSetter loading[] = {{"ring", "opacity", one, NULL}};
    const LnvMachineSetter failed[] = {{"wrong", "opacity", one, NULL}};
    const LnvKeyframe turn[] = {{0.0f, lnv_anim_value_f32(0.0f), lnv_easing_preset(LNV_EASE_LINEAR)}, {1.0f, lnv_anim_value_f32(360.0f), lnv_easing_preset(LNV_EASE_LINEAR)}};
    const LnvKeyframe shake[] = {{0.0f, lnv_anim_value_f32(0.0f), lnv_easing_preset(LNV_EASE_STANDARD)},  {0.25f, lnv_anim_value_f32(-6.0f), lnv_easing_preset(LNV_EASE_STANDARD)},
                                 {0.5f, lnv_anim_value_f32(6.0f), lnv_easing_preset(LNV_EASE_STANDARD)},  {0.75f, lnv_anim_value_f32(-4.0f), lnv_easing_preset(LNV_EASE_STANDARD)},
                                 {1.0f, lnv_anim_value_f32(0.0f), lnv_easing_preset(LNV_EASE_STANDARD)}};
    LnvMachineTrack turns, shakes;
    LnvMachineState states[4];
    LnvMachineTransition ways[7];
    LnvMachineInput inputs[2];
    LnvMachinePropertyTiming late;
    LnvMachineDesc d = lnv_machine_desc_default();
    LnvMachine *m = NULL;
    LnvResult r;
    static const struct { const char *from, *to, *on; int64_t after_ms; } k_ways[7] = {
        {"paused", "loading", "press", 0},  {"loading", "paused", "press", 0}, {"loading", "failed", "fail", 0}, {"loading", "playing", NULL, 900},
        {"playing", "paused", "press", 0},  {"failed", "loading", "press", 0}, {"failed", "paused", NULL, 1500}};
    uint32_t i;
    memset(&turns, 0, sizeof(turns));
    memset(&shakes, 0, sizeof(shakes));
    memset(states, 0, sizeof(states));
    memset(ways, 0, sizeof(ways));
    memset(inputs, 0, sizeof(inputs));
    memset(&late, 0, sizeof(late));
    turns.target = "ring";
    turns.property = "rotate";
    turns.keyframes = turn;
    turns.keyframe_count = 2u;
    turns.duration_ns = 900 * LNV_NS_PER_MS;
    turns.repeat_count = LNV_ANIM_REPEAT_INFINITE;
    shakes.target = "wrong";
    shakes.property = "translateX";
    shakes.keyframes = shake;
    shakes.keyframe_count = 5u;
    shakes.duration_ns = 400 * LNV_NS_PER_MS;
    states[0].name = "paused";
    states[0].setters = paused;
    states[0].setter_count = 2u;
    states[1].name = "loading";
    states[1].setters = loading;
    states[1].setter_count = 1u;
    states[1].tracks = &turns;
    states[1].track_count = 1u;
    states[2].name = "playing";
    states[2].setters = playing;
    states[2].setter_count = 2u;
    states[3].name = "failed";
    states[3].setters = failed;
    states[3].setter_count = 1u;
    states[3].tracks = &shakes;
    states[3].track_count = 1u;
    for (i = 0u; i < 7u; ++i) {
        ways[i].from = k_ways[i].from;
        ways[i].to = k_ways[i].to;
        ways[i].trigger = k_ways[i].on;
        ways[i].after_ns = k_ways[i].after_ms * LNV_NS_PER_MS;
    }
    inputs[0].name = "press";
    inputs[0].trigger = true;
    inputs[1].name = "fail";
    inputs[1].trigger = true;
    late.target = "ring";                                /* what is loaded within 150 ms never shows it */
    late.property = "opacity";
    late.timing = lnv_machine_timing(160 * LNV_NS_PER_MS, LNV_EASE_EASE_OUT);
    late.timing.delay_ns = 150 * LNV_NS_PER_MS;
    d.states = states;
    d.state_count = 4u;
    d.transitions = ways;
    d.transition_count = 7u;
    d.inputs = inputs;
    d.input_count = 2u;
    d.timing = lnv_machine_timing(160 * LNV_NS_PER_MS, LNV_EASE_EASE_OUT);
    d.property_timings = &late;
    d.property_timing_count = 1u;
    r = lnv_machine_create(lnv_ui_context(ui), &d, &m);
    if (r == LNV_OK) r = lnv_node_set_machine(ui, node, m);
    lnv_machine_release(m);
    return r;
}

/* `puck` is where the pointer is while it is held; let go, it goes back with the speed that it had. */
static LnvResult gal_mot_drag_machine(LnvUi *ui, LnvNode node)
{
    const LnvMachineSetter follows[] = {{"puck", "translateX", lnv_value_float(0.0f), "x"}, {"puck", "scale", lnv_value_float(1.25f), NULL}};
    LnvMachineState states[2];
    LnvMachineTransition ways[2];
    LnvMachineInput inputs[2];
    LnvMachineTest held, free_;
    LnvMachineDesc d = lnv_machine_desc_default();
    LnvMachine *m = NULL;
    LnvResult r;
    memset(states, 0, sizeof(states));
    memset(ways, 0, sizeof(ways));
    memset(inputs, 0, sizeof(inputs));
    inputs[0].name = "x";
    inputs[0].initial = lnv_value_float(0.0f);
    inputs[1].name = "held";
    inputs[1].initial = lnv_value_bool(false);
    held.input = free_.input = "held";
    held.op = free_.op = LNV_MACHINE_EQ;
    held.number = 1.0f;
    free_.number = 0.0f;
    states[0].name = "rest";
    states[1].name = "held";
    states[1].setters = follows;
    states[1].setter_count = 2u;
    ways[0].from = "rest";
    ways[0].to = "held";
    ways[0].tests = &held;
    ways[1].from = "held";
    ways[1].to = "rest";
    ways[1].tests = &free_;
    ways[0].test_count = ways[1].test_count = 1u;
    d.states = states;
    d.transitions = ways;
    d.inputs = inputs;
    d.state_count = d.transition_count = d.input_count = 2u;
    d.timing.use_spring = true;
    d.timing.spring = lnv_spring_from_ratio(0.35f, 260.0f);
    r = lnv_machine_create(lnv_ui_context(ui), &d, &m);
    if (r == LNV_OK) r = lnv_node_set_machine(ui, node, m);
    lnv_machine_release(m);
    return r;
}

static void gal_on_mot_machine(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    if (ev->type == LNV_UI_EVENT_MACHINE_CHANGED) {
        (void)lnv_node_set_string(ui, st->mot_state_text, LNV_PROP_TEXT, ((const LnvMachineChangedEventArgs *)ev->args)->to);
    } else if (ev->type == LNV_UI_EVENT_CLICK) {
        (void)lnv_node_machine_fire(ui, st->mot_play_btn, ev->current.id == st->mot_fail_btn.id ? "fail" : "press");
    } else if (ev->input != NULL && ev->type == LNV_UI_EVENT_POINTER_DOWN) {
        st->mot_dragging = lnv_node_capture_pointer(ui, st->mot_track, ev->input->u.pointer.pointer_id) == LNV_OK;
        st->mot_drag_x = ev->input->u.pointer.x;
        (void)lnv_node_machine_set_number(ui, st->mot_track, "x", 0.0f);
        (void)lnv_node_machine_set_bool(ui, st->mot_track, "held", st->mot_dragging);
    } else if (ev->input != NULL && ev->type == LNV_UI_EVENT_POINTER_MOVE) {
        if (st->mot_dragging) (void)lnv_node_machine_set_number(ui, st->mot_track, "x", ev->input->u.pointer.x - st->mot_drag_x);
    } else {
        st->mot_dragging = false;
        (void)lnv_node_machine_set_bool(ui, st->mot_track, "held", false);
    }
}

static LnvNode gal_mot_machine_icon(LnvUi *ui, const char *name, const char *icon, float scale)
{
    LnvNode n = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_ICON, &n) != LNV_OK) return n;
    (void)lnv_node_set_name(ui, n, name);
    (void)lnv_node_set_string(ui, n, LNV_PROP_ICON_NAME, icon);
    (void)lnv_node_set_float(ui, n, LNV_PROP_ICON_SIZE, 24.0f);
    (void)lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 0.0f);
    (void)lnv_node_set_float(ui, n, LNV_PROP_SCALE, scale);
    return n;
}

static void gal_build_machines(LnvGalleryState *st, LnvNode page)
{
    static const uint32_t pointer[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_UP, LNV_UI_EVENT_POINTER_CANCEL};
    LnvUi *ui = st->ui;
    LnvNode body = {0u}, row = {0u}, face = {0u}, puck = {0u};
    const LnvColor8 accent = (st->accent_color.a != 0u) ? st->accent_color : lnv_color8(47u, 111u, 235u, 255u);
    uint32_t i;
    if (gal_mot_icons(ui) != LNV_OK) return;
    (void)lnv_node_append(ui, page, gal_make_card(ui, "State machines: click again while it loads; drag the dot and let go", &body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) != LNV_OK) return;
    (void)lnv_node_append(ui, body, row);
    (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 12.0f);
    (void)lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);

    st->mot_play_btn = gal_make_mot_btn(ui, "", 1u);
    (void)lnv_node_set_string(ui, st->mot_play_btn, LNV_PROP_ACCESSIBLE_NAME, "Play or pause");
    if (lnv_node_create(ui, LNV_WIDGET_STACK, &face) == LNV_OK) {
        (void)lnv_node_set_length(ui, face, LNV_PROP_WIDTH, lnv_length_dp(24.0f));
        (void)lnv_node_set_length(ui, face, LNV_PROP_HEIGHT, lnv_length_dp(24.0f));
        (void)lnv_node_append(ui, face, gal_mot_machine_icon(ui, "go", "gal-play", 0.6f));
        (void)lnv_node_append(ui, face, gal_mot_machine_icon(ui, "pause", "gal-pause", 0.6f));
        (void)lnv_node_append(ui, face, gal_mot_machine_icon(ui, "wrong", "warning", 1.0f));
        (void)lnv_node_append(ui, face, gal_mot_machine_icon(ui, "ring", "gal-ring", 1.0f));
        (void)lnv_node_append(ui, st->mot_play_btn, face);
    }
    (void)lnv_node_append(ui, row, st->mot_play_btn);
    st->mot_fail_btn = gal_make_mot_btn(ui, "Fail to load", 1u);
    (void)lnv_node_append(ui, row, st->mot_fail_btn);
    st->mot_state_text = gal_make_text(ui, "paused", 13.0f);
    (void)lnv_node_set_length(ui, st->mot_state_text, LNV_PROP_WIDTH, lnv_length_dp(64.0f));
    (void)lnv_node_append(ui, row, st->mot_state_text);

    if (lnv_node_create(ui, LNV_WIDGET_STACK, &st->mot_track) == LNV_OK) {
        (void)lnv_node_set_length(ui, st->mot_track, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
        (void)lnv_node_set_length(ui, st->mot_track, LNV_PROP_HEIGHT, lnv_length_dp(40.0f));
        gal_set_bg(ui, st->mot_track, lnv_color8(148u, 163u, 184u, 48u));
        gal_set_border(ui, st->mot_track, lnv_color8(148u, 163u, 184u, 96u), 1.0f, 20.0f);
        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &puck) == LNV_OK) {
            (void)lnv_node_set_name(ui, puck, "puck");
            (void)lnv_node_set_length(ui, puck, LNV_PROP_WIDTH, lnv_length_dp(24.0f));
            (void)lnv_node_set_length(ui, puck, LNV_PROP_HEIGHT, lnv_length_dp(24.0f));
            (void)lnv_node_set_enum(ui, puck, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_CENTER);
            (void)lnv_node_set_enum(ui, puck, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_CENTER);
            gal_set_bg(ui, puck, accent);
            gal_set_border(ui, puck, accent, 0.0f, 12.0f);
            (void)lnv_node_append(ui, st->mot_track, puck);
        }
        (void)lnv_node_append(ui, row, st->mot_track);
        (void)gal_mot_drag_machine(ui, st->mot_track);
        for (i = 0u; i < LNV_ARRAY_COUNT(pointer); ++i) (void)lnv_node_on(ui, st->mot_track, pointer[i], 0u, gal_on_mot_machine, st, NULL);
    }
    (void)gal_mot_play_machine(ui, st->mot_play_btn);
    (void)lnv_node_on(ui, st->mot_play_btn, LNV_UI_EVENT_MACHINE_CHANGED, 0u, gal_on_mot_machine, st, NULL);
    (void)lnv_node_on(ui, st->mot_play_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_machine, st, NULL);
    (void)lnv_node_on(ui, st->mot_fail_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_machine, st, NULL);
}

static void gal_build_motion_page(LnvGalleryState *st, LnvNode parent)
{
    static const char *const k_tabs[3] = {"Overview", "Details", "Activity"};
    LnvUi *ui = st->ui;
    LnvNode top_row = {0u}, left_col = {0u}, right_col = {0u}, btn_row = {0u}, tab_row = {0u};
    LnvValue v_stagger;
    LnvColor8 accent = (st->accent_color.a != 0u) ? st->accent_color : lnv_color8(47u, 111u, 235u, 255u);
    unsigned i;

    (void)lnv_ui_enable_motion(ui);
    memset(&v_stagger, 0, sizeof(v_stagger));
    v_stagger.type = LNV_VALUE_DURATION;
    v_stagger.u.duration_ns = 30000000LL;
    st->mot_next_task_id = 3u;
    st->mot_active_tab = 0u;
    st->mot_detail_open = false;

    if (lnv_node_create(ui, LNV_WIDGET_ROW, &top_row) != LNV_OK) return;
    (void)lnv_node_set_float(ui, top_row, LNV_PROP_GAP, 16.0f);

    /* Left column: Task list (Add / Reorder / Remove) + Motion Dialog trigger. */
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &left_col) == LNV_OK) {
        (void)lnv_node_set_float(ui, left_col, LNV_PROP_GAP, 8.0f);
        if (lnv_node_create(ui, LNV_WIDGET_ROW, &btn_row) == LNV_OK) {
            (void)lnv_node_set_float(ui, btn_row, LNV_PROP_GAP, 6.0f);
            st->mot_add_btn = gal_make_mot_btn(ui, "Add Task", 0u);
            st->mot_reorder_btn = gal_make_mot_btn(ui, "Reorder", 1u);
            st->mot_remove_btn = gal_make_mot_btn(ui, "Remove", 1u);
            st->mot_dialog_btn = gal_make_mot_btn(ui, "Dialog", 1u);
            (void)lnv_node_on(ui, st->mot_add_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_click, st, NULL);
            (void)lnv_node_on(ui, st->mot_reorder_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_click, st, NULL);
            (void)lnv_node_on(ui, st->mot_remove_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_click, st, NULL);
            (void)lnv_node_on(ui, st->mot_dialog_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_click, st, NULL);
            (void)lnv_node_append(ui, btn_row, st->mot_add_btn);
            (void)lnv_node_append(ui, btn_row, st->mot_reorder_btn);
            (void)lnv_node_append(ui, btn_row, st->mot_remove_btn);
            (void)lnv_node_append(ui, btn_row, st->mot_dialog_btn);
            (void)lnv_node_append(ui, left_col, btn_row);
        }
        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &st->mot_task_list) == LNV_OK) {
            (void)lnv_node_set_float(ui, st->mot_task_list, LNV_PROP_GAP, 6.0f);
            (void)lnv_node_set(ui, st->mot_task_list, LNV_PROP_MOTION_STAGGER, &v_stagger);
            gal_mot_add_task_row(st, "Task #1");
            gal_mot_add_task_row(st, "Task #2");
            gal_mot_add_task_row(st, "Task #3");
            (void)lnv_node_append(ui, left_col, st->mot_task_list);
        }
        (void)lnv_node_append(ui, top_row, left_col);
    }

    /* Right column: Shared-element Tab Underline + Cover Art Fly to Detail. */
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &right_col) == LNV_OK) {
        (void)lnv_node_set_float(ui, right_col, LNV_PROP_GAP, 10.0f);
        if (lnv_node_create(ui, LNV_WIDGET_ROW, &tab_row) == LNV_OK) {
            (void)lnv_node_set_float(ui, tab_row, LNV_PROP_GAP, 8.0f);
            for (i = 0u; i < 3u; ++i) {
                LnvNode tcol = {0u}, line = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &tcol) != LNV_OK) continue;
                st->mot_tab_btns[i] = gal_make_mot_btn(ui, k_tabs[i], 2u);
                (void)lnv_node_on(ui, st->mot_tab_btns[i], LNV_UI_EVENT_CLICK, 0u, gal_on_mot_click, st, NULL);
                (void)lnv_node_append(ui, tcol, st->mot_tab_btns[i]);
                if (lnv_node_create(ui, LNV_WIDGET_PANEL, &line) == LNV_OK) {
                    (void)lnv_node_set_length(ui, line, LNV_PROP_WIDTH, lnv_length_dp(64.0f));
                    (void)lnv_node_set_length(ui, line, LNV_PROP_HEIGHT, lnv_length_dp(3.0f));
                    gal_set_bg(ui, line, accent);
                    (void)lnv_node_set_string(ui, line, LNV_PROP_MOTION_ID, "gal-tab-line");
                    (void)lnv_node_set_enum(ui, line, LNV_PROP_VISIBILITY, (i == 0u) ? 0u : 2u);
                    (void)lnv_node_append(ui, tcol, line);
                    st->mot_tab_lines[i] = line;
                }
                (void)lnv_node_append(ui, tab_row, tcol);
            }
            (void)lnv_node_append(ui, right_col, tab_row);
        }
        st->mot_cover_toggle_btn = gal_make_mot_btn(ui, "Toggle Detail Fly", 1u);
        (void)lnv_node_on(ui, st->mot_cover_toggle_btn, LNV_UI_EVENT_CLICK, 0u, gal_on_mot_click, st, NULL);
        (void)lnv_node_append(ui, right_col, st->mot_cover_toggle_btn);
        if (lnv_node_create(ui, LNV_WIDGET_STACK, &st->mot_cover_host) == LNV_OK) {
            gal_mot_rebuild_cover(st);
            (void)lnv_node_append(ui, right_col, st->mot_cover_host);
        }
        (void)lnv_node_append(ui, top_row, right_col);
    }

    (void)lnv_node_append(ui, parent, top_row);
    gal_build_machines(st, parent);
}

/* ==== Colors beyond sRGB, and brighter than white (T6-REF-01, RFC-0055) ========================= */

enum { GAL_HUES = 7, GAL_LIGHTS = 8 };

/* The hues of a P3 display from red to red: what it can show at most. */
static void gal_color_hues(LnvColor out[GAL_HUES])
{
    static const float rgb[GAL_HUES][3] = {{1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 1.0f},
                                           {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}};
    int i;
    for (i = 0; i < GAL_HUES; ++i) out[i] = lnv_color_p3(rgb[i][0], rgb[i][1], rgb[i][2], 1.0f);
}

/* Above, the colors as they are; below, the nearest ones of sRGB. */
static void gal_canvas_draw_hues(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    const float half = bounds.h * 0.5f;
    LnvPaint across = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    LnvColor hues[GAL_HUES];
    LnvWideStop wide[GAL_HUES];
    LnvGradientStop plain[GAL_HUES];
    LnvPaint p;
    int i;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);
    across.kind = LNV_PAINT_LINEAR_GRADIENT;
    across.p0 = lnv_vec2(bounds.x, 0.0f);
    across.p1 = lnv_vec2(bounds.x + bounds.w, 0.0f);
    gal_color_hues(hues);
    for (i = 0; i < GAL_HUES; ++i) {
        wide[i] = lnv_wide_stop((float)i / (float)(GAL_HUES - 1), hues[i]);
        plain[i] = wide[i].stop;
    }
    p = lnv_paint_wide_stops(across, wide, (uint32_t)GAL_HUES);
    lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x, bounds.y, bounds.w, half), &p);
    p = across;
    p.stops = plain;
    p.stop_count = (uint32_t)GAL_HUES;
    lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x, bounds.y + half, bounds.w, half), &p);
}

/* White, twice as bright, three times... An `auto` window switches the headroom of the display on for this, and off again after it. */
static void gal_canvas_draw_light(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    const LnvColor white = lnv_color8_to_linear(lnv_color8(255u, 255u, 255u, 255u));
    const LnvPaint ground = lnv_paint_solid(lnv_color8(15u, 23u, 42u, 255u));
    const float gap = 6.0f, w = (bounds.w - gap) / (float)GAL_LIGHTS;
    int i;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);
    lnv_canvas_fill_rect(canvas, bounds, &ground);
    for (i = 0; i < GAL_LIGHTS; ++i) {
        const LnvPaint p = lnv_paint_wide(lnv_color_light(white, (float)(i + 1)));
        lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x + gap + (float)i * w, bounds.y + gap, w - gap, bounds.h - 2.0f * gap), &p);
    }
}

/* A square of the nearest sRGB color with a disc of the color itself: only properties, no drawing. */
static LnvNode gal_make_color_pair(LnvUi *ui, const char *label, LnvColor c)
{
    LnvNode col = {0u}, square = {0u}, disc = {0u};
    LnvValue v = lnv_value_color_wide(c);
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) != LNV_OK) return col;
    (void)lnv_node_set_float(ui, col, LNV_PROP_GAP, 3.0f);
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &square) == LNV_OK) {
        (void)lnv_node_append(ui, col, square);
        (void)lnv_node_set_length(ui, square, LNV_PROP_WIDTH, lnv_length_dp(64.0f));
        (void)lnv_node_set_length(ui, square, LNV_PROP_HEIGHT, lnv_length_dp(48.0f));
        gal_set_bg(ui, square, lnv_color_fit_srgb8(c));
        gal_set_padding(ui, square, 16.0f, 8.0f, 16.0f, 8.0f);
        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &disc) == LNV_OK) {
            (void)lnv_node_append(ui, square, disc);
            gal_set_border(ui, disc, lnv_color8(0u, 0u, 0u, 0u), 0.0f, 16.0f);
            (void)lnv_node_set_length(ui, disc, LNV_PROP_WIDTH, lnv_length_dp(32.0f));
            (void)lnv_node_set_length(ui, disc, LNV_PROP_HEIGHT, lnv_length_dp(32.0f));
            (void)lnv_node_set(ui, disc, LNV_PROP_BACKGROUND, &v);
        }
    }
    (void)lnv_node_append(ui, col, gal_make_text(ui, label, 11.0f));
    return col;
}

static void gal_add_color_canvas(LnvUi *ui, LnvNode parent, float height, LnvUiCanvasDrawFn draw, const char *name)
{
    LnvNode cv = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_CANVAS, &cv) != LNV_OK) return;
    (void)lnv_node_set_length(ui, cv, LNV_PROP_HEIGHT, lnv_length_dp(height));
    (void)lnv_node_set_string(ui, cv, LNV_PROP_ACCESSIBLE_NAME, name);
    (void)lnv_ui_canvas_set_draw(ui, cv, draw, NULL);
    (void)lnv_node_append(ui, parent, cv);
}

static void gal_build_color_page(LnvGalleryState *st, LnvNode page)
{
    static const struct {
        const char *label;
        float r, g, b;
    } pairs[5] = {{"red", 1.0f, 0.0f, 0.0f}, {"orange", 1.0f, 0.45f, 0.1f}, {"green", 0.0f, 1.0f, 0.0f}, {"cyan", 0.0f, 0.9f, 0.9f},
                  {"pink", 1.0f, 0.2f, 0.6f}};
    LnvUi *ui = st->ui;
    LnvNode body = {0u}, row = {0u};
    int i;

    (void)lnv_node_append(ui, page, gal_make_card(ui, "This window (lnv_window_color_auto)", &body));
    st->color_state_text = gal_make_text(ui, "", 12.0f);
    (void)lnv_node_append(ui, body, st->color_state_text);
    st->color_state_said[0] = '\0';
    st->current_page = LNV_GAL_PAGE_COLOR;
    lnv_gallery_update_color_state(st);

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Display P3 above, the nearest sRGB below", &body));
    gal_add_color_canvas(ui, body, 48.0f, gal_canvas_draw_hues, "Hues of Display P3 and the nearest hues of sRGB");
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f);
        for (i = 0; i < 5; ++i) {
            (void)lnv_node_append(ui, row, gal_make_color_pair(ui, pairs[i].label, lnv_color_p3(pairs[i].r, pairs[i].g, pairs[i].b, 1.0f)));
        }
        (void)lnv_node_append(ui, body, row);
    }
    (void)lnv_node_append(ui, body, gal_make_text(ui, "On a wide gamut display every square has a disc in it. On others the squares are plain.",
                                                  11.0f));

    (void)lnv_node_append(ui, page, gal_make_card(ui, "White, and 2 to 8 times as bright", &body));
    gal_add_color_canvas(ui, body, 32.0f, gal_canvas_draw_light, "Eight steps of light, the first is white");
    (void)lnv_node_append(ui, body, gal_make_text(ui, "With HDR on, the steps get brighter up to what the display can do. Without, all are white.",
                                                  11.0f));
}

void lnv_gallery_update_color_state(LnvGalleryState *st)
{
    char said[sizeof(st->color_state_said)] = "Nobody told: this page is not in a window of lnv_app.";
    if (st == NULL || st->current_page != LNV_GAL_PAGE_COLOR || st->color_state_text.id == 0u) return;
    if (st->opts.color_state != NULL) st->opts.color_state(st->opts.callback_user, st, said, sizeof(said));
    if (strcmp(said, st->color_state_said) == 0) return;
    memcpy(st->color_state_said, said, sizeof(said));
    (void)lnv_node_set_string(st->ui, st->color_state_text, LNV_PROP_TEXT, said);
}

/* ---- SVG icons and pictures (T6-PAR-11, RFC-0056) -------------------------------------------- */

/* gallery_icons.h and gallery_pictures.h are made by the tool svgc of the files in svg/ */
#define GAL_SVG_PICTURE_W 320.0f
#define GAL_SVG_PICTURE_H 200.0f

static const struct {
    const char *name;
    LnvResult (*make)(LnvContext *ctx, LnvDrawing **out_drawing);
} g_gal_svg_icons[] = {
#define GAL_SVG_ICON(name, make) {"svg-" name, make},   /* the built-in icons have some of these names */
    GAL_ICON_LIST(GAL_SVG_ICON)
#undef GAL_SVG_ICON
};

static LnvNode gal_make_svg_icon(LnvUi *ui, size_t index, float size)
{
    LnvNode icon = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_ICON, &icon) == LNV_OK) {
        (void)lnv_node_set_string(ui, icon, LNV_PROP_ICON_NAME, g_gal_svg_icons[index].name);
        (void)lnv_node_set_float(ui, icon, LNV_PROP_ICON_SIZE, size);
    }
    return icon;
}

static LnvNode gal_make_svg_row(LnvUi *ui, const char *label, float size, float gap)
{
    LnvNode row = {0u}, text;
    size_t i;
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) != LNV_OK) return row;
    (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, gap);
    if (label != NULL) {
        text = gal_make_text(ui, label, 12.0f);
        (void)lnv_node_set_length(ui, text, LNV_PROP_WIDTH, lnv_length_dp(24.0f));
        (void)lnv_node_append(ui, row, text);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(g_gal_svg_icons); ++i) (void)lnv_node_append(ui, row, gal_make_svg_icon(ui, i, size));
    return row;
}

static LnvNode gal_make_svg_button(LnvUi *ui, size_t icon, const char *label, uint32_t variant, bool enabled)
{
    LnvNode button = {0u}, row = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &button) != LNV_OK) return button;
    (void)lnv_node_set_enum(ui, button, LNV_PROP_VARIANT, variant);
    (void)lnv_node_set_bool(ui, button, LNV_PROP_ENABLED, enabled);
    (void)lnv_node_set_string(ui, button, LNV_PROP_ACCESSIBLE_NAME, label);
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 6.0f);
        (void)lnv_node_append(ui, row, gal_make_svg_icon(ui, icon, 16.0f));
        (void)lnv_node_append(ui, row, gal_make_text(ui, label, 13.0f));
        (void)lnv_node_append(ui, button, row);
    }
    return button;
}

/* As large as the slider says. What is in the middle of the view stays there. */
static void gal_svg_zoom(LnvGalleryState *st, float zoom)
{
    const LnvRect view = lnv_node_bounds(st->ui, st->svg_view);
    LnvValue v;
    LnvVec2 at = {0.0f, 0.0f};
    float before = 1.0f;
    char said[48];
    if (lnv_node_get(st->ui, st->svg_picture, LNV_PROP_WIDTH, &v) == LNV_OK && v.type == LNV_VALUE_LENGTH && v.u.length.value > 0.0f) before = v.u.length.value / GAL_SVG_PICTURE_W;
    if (lnv_node_get(st->ui, st->svg_view, LNV_PROP_SCROLL_OFFSET, &v) == LNV_OK && v.type == LNV_VALUE_POINT) at = v.u.vec2;
    (void)lnv_node_set_length(st->ui, st->svg_picture, LNV_PROP_WIDTH, lnv_length_dp(GAL_SVG_PICTURE_W * zoom));
    (void)lnv_node_set_length(st->ui, st->svg_picture, LNV_PROP_HEIGHT, lnv_length_dp(GAL_SVG_PICTURE_H * zoom));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2.x = lnv_maxf(0.0f, (at.x + view.w * 0.5f) * zoom / before - view.w * 0.5f);
    v.u.vec2.y = lnv_maxf(0.0f, (at.y + view.h * 0.5f) * zoom / before - view.h * 0.5f);
    (void)lnv_node_set(st->ui, st->svg_view, LNV_PROP_SCROLL_OFFSET, &v);
    (void)snprintf(said, sizeof(said), "%.1f x, %.0f x %.0f", (double)zoom, (double)(GAL_SVG_PICTURE_W * zoom), (double)(GAL_SVG_PICTURE_H * zoom));
    (void)lnv_node_set_string(st->ui, st->svg_readout, LNV_PROP_TEXT, said);
}

static void gal_on_svg_slider_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    LnvValue v;
    LNV_UNUSED(ev);
    if (st == NULL || st->svg_slider.id == 0u) return;
    if (lnv_node_get(ui, st->svg_slider, LNV_PROP_VALUE, &v) == LNV_OK && v.type == LNV_VALUE_FLOAT) gal_svg_zoom(st, v.u.f);
}

static void gal_build_svg_page(LnvGalleryState *st, LnvNode page)
{
    static const float sizes[4] = {16.0f, 20.0f, 24.0f, 32.0f};
    static const struct {
        const char *label;
        LnvColor8 background, foreground;
    } sides[2] = {{"on light", {250u, 250u, 252u, 255u}, {30u, 41u, 59u, 255u}}, {"on dark", {24u, 27u, 34u, 255u}, {226u, 232u, 240u, 255u}}};
    LnvUi *ui = st->ui;
    LnvDrawing *drawing = NULL;
    LnvNode body = {0u}, row = {0u}, panel = {0u};
    size_t i;

    for (i = 0u; i < LNV_ARRAY_COUNT(g_gal_svg_icons); ++i) {
        if (g_gal_svg_icons[i].make(st->ctx, &drawing) != LNV_OK) continue;
        (void)lnv_ui_icon_register_drawing(ui, g_gal_svg_icons[i].name, drawing, 0u);
        lnv_drawing_release(drawing);
        drawing = NULL;
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "One set of icons at four sizes", &body));
    for (i = 0u; i < LNV_ARRAY_COUNT(sizes); ++i) {
        char label[16];
        (void)snprintf(label, sizeof(label), "%.0f", (double)sizes[i]);
        (void)lnv_node_append(ui, body, gal_make_svg_row(ui, label, sizes[i], 10.0f));
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "currentColor is the color of the text around it", &body));
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f);
        (void)lnv_node_append(ui, row, gal_make_svg_button(ui, 9u, "Delete", LNV_PROP_VARIANT_SECONDARY, true));
        (void)lnv_node_append(ui, row, gal_make_svg_button(ui, 5u, "Send", LNV_PROP_VARIANT_PRIMARY, true));
        (void)lnv_node_append(ui, row, gal_make_svg_button(ui, 2u, "Download", LNV_PROP_VARIANT_SECONDARY, false));
        (void)lnv_node_append(ui, body, row);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f);
        (void)lnv_node_set_bool(ui, row, LNV_PROP_WRAP, true);
        for (i = 0u; i < 2u; ++i) {
            if (lnv_node_create(ui, LNV_WIDGET_PANEL, &panel) != LNV_OK) continue;
            gal_set_bg(ui, panel, sides[i].background);
            gal_set_border(ui, panel, lnv_color8(148u, 163u, 184u, 96u), 1.0f, 6.0f);
            gal_set_padding(ui, panel, 10.0f, 8.0f, 10.0f, 8.0f);
            (void)lnv_node_set_color(ui, panel, LNV_PROP_FOREGROUND, sides[i].foreground);
            (void)lnv_node_append(ui, panel, gal_make_svg_row(ui, NULL, 20.0f, 8.0f));
            (void)lnv_node_append(ui, row, panel);
        }
        (void)lnv_node_append(ui, body, row);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "A picture with gradients, a clip and a mask: 1.7 KB, sharp at any size", &body));
    if (st->svg_image.id == 0u && st->r2d != NULL && gal_picture_landscape(st->ctx, &drawing) == LNV_OK) {
        (void)lnv_render2d_image_from_drawing(st->r2d, drawing, &st->svg_image);
        lnv_drawing_release(drawing);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 12.0f);
        if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &st->svg_slider) == LNV_OK) {
            (void)lnv_node_set_length(ui, st->svg_slider, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
            (void)lnv_node_set_float(ui, st->svg_slider, LNV_PROP_MIN, 1.0f);
            (void)lnv_node_set_float(ui, st->svg_slider, LNV_PROP_MAX, 16.0f);
            (void)lnv_node_set_float(ui, st->svg_slider, LNV_PROP_STEP, 0.1f);
            (void)lnv_node_set_float(ui, st->svg_slider, LNV_PROP_VALUE, 1.0f);
            (void)lnv_node_set_string(ui, st->svg_slider, LNV_PROP_ACCESSIBLE_NAME, "Size of the picture");
            (void)lnv_node_on(ui, st->svg_slider, LNV_UI_EVENT_CHANGE, 0u, gal_on_svg_slider_change, st, NULL);
            (void)lnv_node_append(ui, row, st->svg_slider);
        }
        st->svg_readout = gal_make_text(ui, "", 12.0f);
        (void)lnv_node_append(ui, row, st->svg_readout);
        (void)lnv_node_append(ui, body, row);
    }
    if (lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &st->svg_view) == LNV_OK) {
        (void)lnv_node_set_enum(ui, st->svg_view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO);
        (void)lnv_node_set_length(ui, st->svg_view, LNV_PROP_HEIGHT, lnv_length_dp(GAL_SVG_PICTURE_H));
        if (lnv_node_create(ui, LNV_WIDGET_IMAGE, &st->svg_picture) == LNV_OK) {
            LnvValue v;
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_IMAGE;
            v.u.image = st->svg_image;
            if (st->svg_image.id != 0u) (void)lnv_node_set(ui, st->svg_picture, LNV_PROP_SOURCE, &v);
            (void)lnv_node_set_string(ui, st->svg_picture, LNV_PROP_ACCESSIBLE_NAME, "Mountains at a lake, evening");
            (void)lnv_node_append(ui, st->svg_view, st->svg_picture);
        }
        (void)lnv_node_append(ui, body, st->svg_view);
        gal_svg_zoom(st, 1.0f);
    }
}

/* ---- A 3D scene in the UI (T6-VAL-01, RFC-0024) ----------------------------------------------- */

#if defined(LNV_HAS_VIEWPORT3D)

#define GAL_RING_PARTS 64u
#define GAL_RING_SIDES 24u

struct GalScene3D {
    LnvRender3D *r3d;
    LnvScene3D *scene;
    LnvR3dEnv env;
    LnvR3dMesh ring, box;
    LnvR3dMaterial gold, blue, red;
    LnvS3dClip spin;
    bool spins;
};

static void gal_cleanup_3d(LnvGalleryState *st)
{
    struct GalScene3D *s = st->scene3d;
    st->v3d_view.id = st->v3d_flat.id = st->v3d_spin.id = 0u;
    if (s == NULL) return;
    st->scene3d = NULL;
    lnv_s3d_destroy(s->scene);
    if (s->r3d != NULL) {
        lnv_r3d_env_destroy(s->r3d, s->env);
        lnv_r3d_material_destroy(s->r3d, s->gold);
        lnv_r3d_material_destroy(s->r3d, s->blue);
        lnv_r3d_material_destroy(s->r3d, s->red);
        lnv_r3d_mesh_destroy(s->r3d, s->ring);
        lnv_r3d_mesh_destroy(s->r3d, s->box);
        lnv_r3d_destroy(s->r3d);
    }
    lnv_free(lnv_context_allocator(st->ctx), s, sizeof(*s), 16u);
}

static LnvResult gal_3d_ring(LnvRender3D *r3d, LnvR3dMesh *out)
{
    static LnvVec3 pos[(GAL_RING_PARTS + 1u) * (GAL_RING_SIDES + 1u)], nrm[(GAL_RING_PARTS + 1u) * (GAL_RING_SIDES + 1u)];
    static uint16_t idx[GAL_RING_PARTS * GAL_RING_SIDES * 6u];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    uint32_t i, k, n = 0u;
    for (i = 0u; i <= GAL_RING_PARTS; ++i) {
        const float a = 6.2831853f * (float)i / (float)GAL_RING_PARTS;
        for (k = 0u; k <= GAL_RING_SIDES; ++k) {
            const float b = 6.2831853f * (float)k / (float)GAL_RING_SIDES;
            nrm[n] = lnv_vec3(cosf(b) * sinf(a), cosf(b) * cosf(a), sinf(b));
            pos[n] = lnv_vec3(sinf(a) + nrm[n].x * 0.28f, cosf(a) + nrm[n].y * 0.28f, nrm[n].z * 0.28f);
            n++;
        }
    }
    for (i = 0u, n = 0u; i < GAL_RING_PARTS; ++i) {
        for (k = 0u; k < GAL_RING_SIDES; ++k) {
            const uint32_t a = i * (GAL_RING_SIDES + 1u) + k, b = a + GAL_RING_SIDES + 1u;
            idx[n++] = (uint16_t)a; idx[n++] = (uint16_t)(b + 1u); idx[n++] = (uint16_t)b;
            idx[n++] = (uint16_t)a; idx[n++] = (uint16_t)(a + 1u); idx[n++] = (uint16_t)(b + 1u);
        }
    }
    md.positions = pos;
    md.normals = nrm;
    md.vertex_count = (uint32_t)LNV_ARRAY_COUNT(pos);
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = n;
    md.flags = LNV_R3D_MESH_RETAIN_CPU_COPY;
    return lnv_r3d_mesh_create(r3d, &md, out);
}

static LnvResult gal_3d_box(LnvRender3D *r3d, LnvR3dMesh *out)   /* from -1 to 1 */
{
    LnvVec3 pos[24], nrm[24];
    uint16_t idx[36];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    uint32_t f, c, n = 0u;
    for (f = 0u; f < 6u; ++f) {
        const uint32_t axis = f / 2u, u = (axis + 1u) % 3u, v = (axis + 2u) % 3u;
        const float side = (f & 1u) != 0u ? -1.0f : 1.0f;
        for (c = 0u; c < 4u; ++c) {
            float p[3] = {0.0f, 0.0f, 0.0f};
            p[axis] = side;
            nrm[f * 4u + c] = lnv_vec3(p[0], p[1], p[2]);
            p[u] = (c == 1u || c == 2u ? 1.0f : -1.0f) * side;
            p[v] = c >= 2u ? 1.0f : -1.0f;
            pos[f * 4u + c] = lnv_vec3(p[0], p[1], p[2]);
        }
        for (c = 1u; c < 3u; ++c) {
            idx[n++] = (uint16_t)(f * 4u);
            idx[n++] = (uint16_t)(f * 4u + c);
            idx[n++] = (uint16_t)(f * 4u + c + 1u);
        }
    }
    md.positions = pos;
    md.normals = nrm;
    md.vertex_count = 24u;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = n;
    md.flags = LNV_R3D_MESH_RETAIN_CPU_COPY;
    return lnv_r3d_mesh_create(r3d, &md, out);
}

static LnvResult gal_3d_paint(LnvRender3D *r3d, float red, float green, float blue, float metallic, float roughness, LnvR3dMaterial *out)
{
    LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
    md.base_color_factor.r = red;
    md.base_color_factor.g = green;
    md.base_color_factor.b = blue;
    md.metallic_factor = metallic;
    md.roughness_factor = roughness;
    return lnv_r3d_material_create(r3d, &md, out);
}

static LnvResult gal_3d_put(LnvScene3D *scene, LnvR3dMesh mesh, LnvR3dMaterial mat, LnvVec3 at, float size, LnvS3dNode *out)
{
    LnvS3dTransform t = lnv_s3d_transform_init();
    LnvS3dNode n = {0u};
    LnvResult r = lnv_s3d_node_create(scene, (LnvS3dNode){0u}, NULL, &n);
    if (r != LNV_OK) return r;
    t.translation = at;
    t.scale = lnv_vec3(size, size, size);
    r = lnv_s3d_node_set_mesh(scene, n, mesh, &mat, 1u);
    if (r == LNV_OK) r = lnv_s3d_node_set_trs(scene, n, &t);
    if (out != NULL) *out = n;
    return r;
}

/* A golden ring, which turns if it is told to, with a box on each side. */
static LnvResult gal_3d_make(LnvGalleryState *st)
{
    static const float times[3] = {0.0f, 2.0f, 4.0f};
    static const float turns[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f};   /* half around, and all */
    struct GalScene3D *s = (struct GalScene3D *)lnv_alloc(lnv_context_allocator(st->ctx), sizeof(*s), 16u);
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dProceduralSkyDesc sky = lnv_r3d_procedural_sky_desc_init();
    LnvS3dAnimChannelDesc ch;
    LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
    LnvS3dNode n = {0u}, ring = {0u};
    LnvResult r;
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(s, 0, sizeof(*s));
    st->scene3d = s;
    r = lnv_r3d_create(st->opts.device, NULL, &s->r3d);
    if (r == LNV_OK) r = lnv_s3d_create(s->r3d, NULL, &s->scene);
    if (r == LNV_OK) r = gal_3d_ring(s->r3d, &s->ring);
    if (r == LNV_OK) r = gal_3d_box(s->r3d, &s->box);
    if (r == LNV_OK) r = gal_3d_paint(s->r3d, 1.0f, 0.72f, 0.30f, 1.0f, 0.25f, &s->gold);
    if (r == LNV_OK) r = gal_3d_paint(s->r3d, 0.05f, 0.25f, 0.85f, 0.0f, 0.4f, &s->blue);
    if (r == LNV_OK) r = gal_3d_paint(s->r3d, 0.85f, 0.08f, 0.10f, 0.0f, 0.4f, &s->red);
    if (r == LNV_OK) r = gal_3d_put(s->scene, s->ring, s->gold, lnv_vec3(0.0f, 0.0f, 0.0f), 1.0f, &ring);
    if (r == LNV_OK) r = gal_3d_put(s->scene, s->box, s->blue, lnv_vec3(-1.9f, -0.6f, 0.0f), 0.35f, NULL);
    if (r == LNV_OK) r = gal_3d_put(s->scene, s->box, s->red, lnv_vec3(1.9f, -0.6f, 0.0f), 0.35f, NULL);
    if (r == LNV_OK) r = lnv_s3d_node_create(s->scene, (LnvS3dNode){0u}, "sun", &n);
    sun.direction = lnv_vec3(-0.45f, -0.8f, -0.4f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    if (r == LNV_OK) r = lnv_s3d_node_set_light(s->scene, n, &sun);
    sky.cubemap_size = 64u;
    if (r == LNV_OK) r = lnv_r3d_env_create_procedural_sky(s->r3d, &sky, &s->env);
    memset(&ch, 0, sizeof(ch));
    ch.target_node = ring;
    ch.path = LNV_S3D_ANIM_ROTATION;
    ch.interpolation = LNV_S3D_INTERP_LINEAR;
    ch.times_sec = times;
    ch.values = turns;
    ch.keyframe_count = 3u;
    cd.name = "spin";
    cd.channels = &ch;
    cd.channel_count = 1u;
    if (r == LNV_OK) r = lnv_s3d_clip_create(s->scene, &cd, &s->spin);
    if (r != LNV_OK) gal_cleanup_3d(st);
    return r;
}

static void gal_on_3d_spin(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvGalleryState *st = (LnvGalleryState *)user;
    LnvS3dClipPlayDesc how = lnv_s3d_clip_play_desc_init();
    struct GalScene3D *s = st->scene3d;
    LNV_UNUSED(ev);
    if (s == NULL) return;
    how.clock = LNV_ANIM_CLOCK_UI;                                    /* the views take it along while they can be seen */
    how.loop = true;
    s->spins = !s->spins && lnv_s3d_clip_play(s->scene, s->spin, &how) == LNV_OK;
    if (!s->spins) (void)lnv_s3d_clip_stop(s->scene, s->spin);
    (void)lnv_node_set_string(ui, st->v3d_spin, LNV_PROP_TEXT, s->spins ? "Stop" : "Turn the ring");
}

static LnvNode gal_make_view3d(LnvGalleryState *st, const char *name, uint32_t controller, const LnvViewport3DConfig *look)
{
    LnvUi *ui = st->ui;
    LnvNode view = {0u};
    if (lnv_node_create(ui, LNV_WIDGET_VIEWPORT3D, &view) != LNV_OK) return view;
    (void)lnv_node_set_string(ui, view, LNV_PROP_ACCESSIBLE_NAME, name);
    (void)lnv_node_set_enum(ui, view, LNV_PROP_CONTROLLER, controller);
    (void)lnv_node_set_length(ui, view, LNV_PROP_HEIGHT, lnv_length_dp(260.0f));
    (void)lnv_viewport3d_set_config(ui, view, look);
    (void)lnv_viewport3d_bind(ui, view, st->scene3d->scene, (LnvS3dNode){0u});
    return view;
}

static void gal_build_3d_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode body = {0u}, stack = {0u};
    LnvValue v;
    LnvViewport3DConfig look = lnv_viewport3d_config_init();

    if (st->opts.device == NULL || lnv_ui_register_widget_viewport3d(ui) != LNV_OK || gal_3d_make(st) != LNV_OK) {
        (void)lnv_node_append(ui, page, gal_make_card(ui, "Viewport3D", &body));
        (void)lnv_node_append(ui, body, gal_make_text(ui, "There is no GPU device for a 3D scene here.", 13.0f));
        return;
    }
    look.env = st->scene3d->env;

    (void)lnv_node_append(ui, page, gal_make_card(ui, "Drag to turn it, with the right button to move it; wheel, + and - zoom; a double click goes back", &body));
    if (lnv_node_create(ui, LNV_WIDGET_STACK, &stack) == LNV_OK) {
        st->v3d_view = gal_make_view3d(st, "A golden ring between two boxes", LNV_PROP_CONTROLLER_ORBIT, &look);
        gal_set_bg(ui, st->v3d_view, lnv_color8(28u, 31u, 38u, 255u));
        gal_set_border(ui, st->v3d_view, lnv_color8(148u, 163u, 184u, 96u), 1.0f, 12.0f);
        (void)lnv_node_append(ui, stack, st->v3d_view);
        if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &st->v3d_spin) == LNV_OK) {
            (void)lnv_node_set_string(ui, st->v3d_spin, LNV_PROP_TEXT, "Turn the ring");
            (void)lnv_node_set_enum(ui, st->v3d_spin, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_END);
            (void)lnv_node_set_enum(ui, st->v3d_spin, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_END);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness_all(12.0f);
            (void)lnv_node_set(ui, st->v3d_spin, LNV_PROP_MARGIN, &v);
            (void)lnv_node_on(ui, st->v3d_spin, LNV_UI_EVENT_CLICK, 0u, gal_on_3d_spin, st, NULL);
            (void)lnv_node_append(ui, stack, st->v3d_spin);
        }
        (void)lnv_node_append(ui, body, stack);
    }

    (void)lnv_node_append(ui, page, gal_make_card(ui, "The same scene without a background, at 60 % opacity: drag to move it", &body));
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &stack) == LNV_OK) {
        gal_set_bg(ui, stack, lnv_color8(186u, 214u, 245u, 255u));
        gal_set_border(ui, stack, lnv_color8(148u, 163u, 184u, 96u), 1.0f, 12.0f);
        st->v3d_flat = gal_make_view3d(st, "The same scene, half transparent", LNV_PROP_CONTROLLER_PAN_ZOOM, &look);
        (void)lnv_node_set_float(ui, st->v3d_flat, LNV_PROP_OPACITY, 0.6f);
        (void)lnv_node_append(ui, stack, st->v3d_flat);
        (void)lnv_node_append(ui, body, stack);
    }
}

#else

static void gal_cleanup_3d(LnvGalleryState *st) { st->scene3d = NULL; }

static void gal_build_3d_page(LnvGalleryState *st, LnvNode page)
{
    LnvNode body = {0u};
    (void)lnv_node_append(st->ui, page, gal_make_card(st->ui, "Viewport3D", &body));
    (void)lnv_node_append(st->ui, body, gal_make_text(st->ui, "This build has no 3D (LNV_ENABLE_VIEWPORT3D).", 13.0f));
}

#endif

static void gal_sync_toolbar_variants(LnvGalleryState *st)
{
    unsigned i;
    LnvColor8 accent = (st->accent_color.a != 0u) ? st->accent_color : lnv_color8(47u, 111u, 235u, 255u);
    LnvColor8 clear = lnv_color8(0u, 0u, 0u, 0u);
    /* Reserve solid primary fill exclusively for real primary actions (e.g. Notify);
       active navigation & theme/density toggles use low-saturation tint (.selected) + Panel indicator bar. */
    for (i = 0u; i < (unsigned)LNV_GAL_PAGE_COUNT; ++i) {
        bool active = (i == (unsigned)st->current_page);
        if (st->nav_buttons[i].id != 0u) {
            (void)lnv_node_set_enum(st->ui, st->nav_buttons[i], LNV_PROP_VARIANT, 2u); /* ghost */
            if (active) {
                (void)lnv_node_add_class(st->ui, st->nav_buttons[i], "selected");
            } else {
                (void)lnv_node_remove_class(st->ui, st->nav_buttons[i], "selected");
            }
        }
        if (st->nav_bars[i].id != 0u) {
            gal_set_bg(st->ui, st->nav_bars[i], active ? accent : clear);
        }
    }
    for (i = 0u; i < 3u; ++i) {
        bool t_active = (i == (unsigned)st->current_theme);
        bool d_active = (i == (unsigned)st->current_density);
        if (st->theme_buttons[i].id != 0u) {
            (void)lnv_node_set_enum(st->ui, st->theme_buttons[i], LNV_PROP_VARIANT, 1u); /* secondary */
            if (t_active) {
                (void)lnv_node_add_class(st->ui, st->theme_buttons[i], "selected");
            } else {
                (void)lnv_node_remove_class(st->ui, st->theme_buttons[i], "selected");
            }
        }
        if (st->theme_bars[i].id != 0u) {
            gal_set_bg(st->ui, st->theme_bars[i], t_active ? accent : clear);
        }
        if (st->density_buttons[i].id != 0u) {
            (void)lnv_node_set_enum(st->ui, st->density_buttons[i], LNV_PROP_VARIANT, 1u); /* secondary */
            if (d_active) {
                (void)lnv_node_add_class(st->ui, st->density_buttons[i], "selected");
            } else {
                (void)lnv_node_remove_class(st->ui, st->density_buttons[i], "selected");
            }
        }
        if (st->density_bars[i].id != 0u) {
            gal_set_bg(st->ui, st->density_bars[i], d_active ? accent : clear);
        }
    }
}

LnvResult lnv_gallery_select_page(LnvGalleryState *st, LnvGalleryPageId page)
{
    LnvNode container = {0u};
    LnvResult r;
    if (st == NULL || st->ui == NULL || st->content_host.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if ((unsigned)page >= (unsigned)LNV_GAL_PAGE_COUNT) page = LNV_GAL_PAGE_OVERVIEW;

    gal_cleanup_overlays(st);
    gal_cleanup_pro_widgets(st);
    gal_cleanup_workbench(st);
    gal_cleanup_motion(st);
    if (st->ext_list_view.id != 0u) {
        (void)lnv_list_view_set_model(st->ui, st->ext_list_view, NULL);
        st->ext_list_view.id = 0u;
    }
    st->ext_detail_title.id = 0u;
    st->ext_detail_meta.id = 0u;
    if (st->active_page_node.id != 0u) {
        (void)lnv_node_destroy(st->ui, st->active_page_node);
        st->active_page_node.id = 0u;
    }
    st->range_slider.id = 0u;
    st->range_progress.id = 0u;
    st->range_readout.id = 0u;
    st->input_primary_tf.id = 0u;
    st->color_state_text.id = 0u;
    st->svg_view.id = st->svg_picture.id = st->svg_slider.id = st->svg_readout.id = 0u;
    gal_cleanup_3d(st);

    r = lnv_node_create(st->ui, LNV_WIDGET_COLUMN, &container);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_float(st->ui, container, LNV_PROP_GAP, 8.0f);
    gal_set_padding(st->ui, container, 12.0f, 10.0f, 12.0f, 12.0f);

    (void)lnv_node_append(st->ui, container, gal_make_text(st->ui, lnv_gallery_page_title(page), 16.0f));

    switch (page) {
    case LNV_GAL_PAGE_OVERVIEW: gal_build_overview_page(st, container); break;
    case LNV_GAL_PAGE_BUTTONS: gal_build_buttons_page(st, container); break;
    case LNV_GAL_PAGE_SELECTION: gal_build_selection_page(st, container); break;
    case LNV_GAL_PAGE_RANGE: gal_build_range_page(st, container); break;
    case LNV_GAL_PAGE_INPUT: gal_build_input_page(st, container); break;
    case LNV_GAL_PAGE_MEDIA: gal_build_media_page(st, container); break;
    case LNV_GAL_PAGE_TEXT: gal_build_text_page(st, container); break;
    case LNV_GAL_PAGE_DPI_THEME: gal_build_dpi_theme_page(st, container); break;
    case LNV_GAL_PAGE_EXTENDED: gal_build_extended_page(st, container); break;
    case LNV_GAL_PAGE_OVERLAYS_TABS: gal_build_overlays_page(st, container); break;
    case LNV_GAL_PAGE_PRO_WIDGETS: gal_build_pro_widgets_page(st, container); break;
    case LNV_GAL_PAGE_WORKBENCH: gal_build_workbench_page(st, container); break;
    case LNV_GAL_PAGE_MOTION: gal_build_motion_page(st, container); break;
    case LNV_GAL_PAGE_COLOR: gal_build_color_page(st, container); break;
    case LNV_GAL_PAGE_SVG: gal_build_svg_page(st, container); break;
    case LNV_GAL_PAGE_3D: gal_build_3d_page(st, container); break;
    default: break;
    }

    r = lnv_node_append(st->ui, st->content_host, container);
    if (r != LNV_OK) {
        (void)lnv_node_destroy(st->ui, container);
        return r;
    }
    st->active_page_node = container;
    st->current_page = page;
    gal_sync_toolbar_variants(st);
    return LNV_OK;
}

LnvResult lnv_gallery_apply_theme(LnvGalleryState *st, LnvBuiltinTheme theme, LnvDensity density)
{
    LnvBuiltinThemeOptions to = lnv_builtin_theme_options_default();
    LnvTheme *th = NULL;
    LnvResult r;
    if (st == NULL || st->ctx == NULL || st->ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    to.density = density;
    r = lnv_theme_create_builtin(st->ctx, theme, &to, &th);
    if (r != LNV_OK) return r;
    {
        LnvValue av;
        if (lnv_theme_token(th, "color.accent", &av) == LNV_OK && av.type == LNV_VALUE_COLOR) {
            st->accent_color = av.u.color;
        }
    }
    r = lnv_ui_set_theme(st->ui, th);
    lnv_theme_release(th);
    if (r != LNV_OK) return r;
    st->current_theme = theme;
    st->current_density = density;
    gal_sync_toolbar_variants(st);
    if (st->opts.on_theme_changed != NULL) {
        st->opts.on_theme_changed(st->opts.callback_user, theme, density);
    }
    return LNV_OK;
}

LnvResult lnv_gallery_init(LnvContext *ctx, LnvUi *ui, LnvRender2D *r2d, const LnvGalleryOptions *opts,
                           LnvGalleryState *out_state)
{
    LnvNode root, dock, header, toolbar, sidebar, scroll;
    LnvResult r;
    unsigned i;
    static const char *const t_labels[3] = {"Light", "Dark", "HC"};
    static const char *const d_labels[3] = {"Regular", "Compact", "Comfy"};

    if (ctx == NULL || ui == NULL || out_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_state, 0, sizeof(*out_state));
    out_state->ctx = ctx;
    out_state->ui = ui;
    out_state->r2d = r2d;
    if (opts != NULL) {
        out_state->opts = *opts;
    } else {
        out_state->opts.initial_page = LNV_GAL_PAGE_OVERVIEW;
        out_state->opts.initial_theme = LNV_BUILTIN_THEME_LIGHT;
        out_state->opts.initial_density = LNV_DENSITY_REGULAR;
    }
    out_state->current_page = out_state->opts.initial_page;
    out_state->current_theme = out_state->opts.initial_theme;
    out_state->current_density = out_state->opts.initial_density;

    r = lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO);
    if (r == LNV_OK) r = lnv_ui_register_widget_date_time_picker(ui); /* with Calendar; not in any of the groups */
    if (r == LNV_OK) r = lnv_ui_register_widget_color_well(ui);       /* with ColorPicker */
    if (r == LNV_OK) r = lnv_ui_register_widget_font_picker(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_effect_text(ui);
    if (r != LNV_OK) return r;

    /* Create procedural 64x32 RGBA test pattern for the Image page. */
    if (r2d != NULL) {
        uint8_t px[64u * 32u * 4u];
        uint32_t x, y;
        LnvRender2DImageDesc id;
        for (y = 0u; y < 32u; ++y) {
            for (x = 0u; x < 64u; ++x) {
                uint8_t *p = &px[(y * 64u + x) * 4u];
                bool checker = (((x / 8u) + (y / 8u)) & 1u) != 0u;
                p[0] = (uint8_t)(40u + x * 3u);
                p[1] = checker ? 210u : 90u;
                p[2] = (uint8_t)(235u - y * 5u);
                p[3] = 255u;
            }
        }
        memset(&id, 0, sizeof(id));
        id.size = (uint32_t)sizeof(id);
        id.width = 64u;
        id.height = 32u;
        id.format = LNV_RENDER2D_IMAGE_RGBA8;
        id.pixels = px;
        id.row_pitch = 64u * 4u;
        if (lnv_render2d_image_create(r2d, &id, &out_state->sample_image) == LNV_OK) {
            out_state->owns_sample_image = true;
        }
    }

    r = lnv_gallery_apply_theme(out_state, out_state->current_theme, out_state->current_density);
    if (r != LNV_OK) {
        lnv_gallery_fini(out_state);
        return r;
    }

    root = lnv_ui_root(ui);
    r = lnv_node_create(ui, LNV_WIDGET_WINDOW, &out_state->window_node);
    if (r != LNV_OK) {
        lnv_gallery_fini(out_state);
        return r;
    }
    (void)lnv_node_set_length(ui, out_state->window_node, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
    (void)lnv_node_set_length(ui, out_state->window_node, LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_PERCENT));
    (void)lnv_node_append(ui, root, out_state->window_node);

    r = lnv_node_create(ui, LNV_WIDGET_DOCK, &dock);
    if (r != LNV_OK) {
        lnv_gallery_fini(out_state);
        return r;
    }
    (void)lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
    (void)lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_PERCENT));
    (void)lnv_node_append(ui, out_state->window_node, dock);

    /* Top bar: optional custom chrome + theme/density toolbar. */
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &header) == LNV_OK) {
        (void)lnv_node_append(ui, dock, header);
        (void)lnv_node_set_enum(ui, header, LNV_PROP_DOCK_SIDE, 1u); /* top */
        gal_set_padding(ui, header, 10.0f, 5.0f, 8.0f, 5.0f);
        gal_set_border(ui, header, lnv_color8(148u, 163u, 184u, 80u), 1.0f, 0.0f);
        if (out_state->opts.include_chrome) {
            (void)lnv_node_set_enum(ui, header, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION);
        }

        if (lnv_node_create(ui, LNV_WIDGET_ROW, &toolbar) == LNV_OK) {
            LnvNode bar_main = {0u};
            (void)lnv_node_set_float(ui, toolbar, LNV_PROP_GAP, 6.0f);
            (void)lnv_node_set_enum(ui, toolbar, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);

            /* Baseline-align title text with header toggle buttons. */
            if (lnv_node_create(ui, LNV_WIDGET_ROW, &bar_main) == LNV_OK) {
                LnvNode title_txt;
                (void)lnv_node_set_float(ui, bar_main, LNV_PROP_GAP, 6.0f);
                (void)lnv_node_set_enum(ui, bar_main, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
                title_txt = gal_make_text(ui,
                                          out_state->opts.window_title != NULL ? out_state->opts.window_title
                                                                               : "Lunivect Gallery v1",
                                          13.0f);
                (void)lnv_node_set_int(ui, title_txt, LNV_PROP_FONT_WEIGHT, 600);
                (void)lnv_node_append(ui, bar_main, title_txt);

                for (i = 0u; i < 3u; ++i) {
                    LnvNode b = {0u}, col = {0u}, bar = {0u};
                    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                        (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, t_labels[i]);
                        gal_set_padding(ui, b, 9.0f, 3.0f, 9.0f, 2.0f);
                        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK) {
                            LnvNode lbl = gal_make_text(ui, t_labels[i], 0.0f);
                            (void)lnv_node_set_float(ui, col, LNV_PROP_GAP, 2.0f);
                            (void)lnv_node_set_enum(ui, col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_STRETCH);
                            if (lbl.id != 0u) (void)lnv_node_append(ui, col, lbl);
                            if (lnv_node_create(ui, LNV_WIDGET_PANEL, &bar) == LNV_OK) {
                                (void)lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(2.0f));
                                gal_set_border(ui, bar, lnv_color8(0u, 0u, 0u, 0u), 0.0f, 1.0f);
                                (void)lnv_node_append(ui, col, bar);
                                out_state->theme_bars[i] = bar;
                            }
                            (void)lnv_node_append(ui, b, col);
                        }
                        (void)lnv_node_on(ui, b, LNV_UI_EVENT_CLICK, 0u, gal_on_theme_click, out_state, NULL);
                        (void)lnv_node_append(ui, bar_main, b);
                        out_state->theme_buttons[i] = b;
                    }
                }
                /* Clear visual group separation between Theme and Density toggle groups. */
                {
                    LnvNode sep = {0u};
                    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &sep) == LNV_OK) {
                        LnvValue mv;
                        (void)lnv_node_set_length(ui, sep, LNV_PROP_WIDTH, lnv_length_dp(1.0f));
                        (void)lnv_node_set_length(ui, sep, LNV_PROP_HEIGHT, lnv_length_dp(14.0f));
                        gal_set_bg(ui, sep, lnv_color8(148u, 163u, 184u, 96u));
                        memset(&mv, 0, sizeof(mv));
                        mv.type = LNV_VALUE_THICKNESS;
                        mv.u.thickness = lnv_thickness(6.0f, 0.0f, 6.0f, 0.0f);
                        (void)lnv_node_set(ui, sep, LNV_PROP_MARGIN, &mv);
                        (void)lnv_node_append(ui, bar_main, sep);
                    }
                }
                for (i = 0u; i < 3u; ++i) {
                    LnvNode b = {0u}, col = {0u}, bar = {0u};
                    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                        (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, d_labels[i]);
                        gal_set_padding(ui, b, 9.0f, 3.0f, 9.0f, 2.0f);
                        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK) {
                            LnvNode lbl = gal_make_text(ui, d_labels[i], 0.0f);
                            (void)lnv_node_set_float(ui, col, LNV_PROP_GAP, 2.0f);
                            (void)lnv_node_set_enum(ui, col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_STRETCH);
                            if (lbl.id != 0u) (void)lnv_node_append(ui, col, lbl);
                            if (lnv_node_create(ui, LNV_WIDGET_PANEL, &bar) == LNV_OK) {
                                (void)lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(2.0f));
                                gal_set_border(ui, bar, lnv_color8(0u, 0u, 0u, 0u), 0.0f, 1.0f);
                                (void)lnv_node_append(ui, col, bar);
                                out_state->density_bars[i] = bar;
                            }
                            (void)lnv_node_append(ui, b, col);
                        }
                        (void)lnv_node_on(ui, b, LNV_UI_EVENT_CLICK, 0u, gal_on_density_click, out_state, NULL);
                        (void)lnv_node_append(ui, bar_main, b);
                        out_state->density_buttons[i] = b;
                    }
                }
                if (out_state->opts.show_new_window_button) {
                    LnvNode nw = {0u};
                    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &nw) == LNV_OK) {
                        (void)lnv_node_set_string(ui, nw, LNV_PROP_TEXT, "+ Window");
                        (void)lnv_node_on(ui, nw, LNV_UI_EVENT_CLICK, 0u, gal_on_new_window_click, out_state, NULL);
                        (void)lnv_node_append(ui, bar_main, nw);
                    }
                }
                (void)lnv_node_append(ui, toolbar, bar_main);
            }
            if (out_state->opts.include_chrome) {
                (void)lnv_node_append(ui, toolbar,
                                      gal_make_chrome_button(ui, "minimize", "window.minimize", LNV_WINDOW_HIT_MINIMIZE));
                (void)lnv_node_append(ui, toolbar,
                                      gal_make_chrome_button(ui, "maximize", "window.maximize", LNV_WINDOW_HIT_MAXIMIZE));
                (void)lnv_node_append(ui, toolbar,
                                      gal_make_chrome_button(ui, "close", "window.close", LNV_WINDOW_HIT_CLOSE));
            }
            (void)lnv_node_append(ui, header, toolbar);
        }
    }

    /* Left navigation sidebar: left-aligned icon + label rows with crisp selected indicator. */
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &sidebar) == LNV_OK) {
        LnvNode nav_col = {0u}, nav_view = {0u};
        (void)lnv_node_append(ui, dock, sidebar);
        (void)lnv_node_set_enum(ui, sidebar, LNV_PROP_DOCK_SIDE, 0u); /* left */
        (void)lnv_node_set_length(ui, sidebar, LNV_PROP_WIDTH, lnv_length_dp(152.0f));
        gal_set_padding(ui, sidebar, 6.0f, 8.0f, 6.0f, 0.0f);
        gal_set_border(ui, sidebar, lnv_color8(148u, 163u, 184u, 80u), 1.0f, 0.0f);
        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &nav_col) == LNV_OK) {
            (void)lnv_node_set_float(ui, nav_col, LNV_PROP_GAP, 3.0f);
            gal_set_padding(ui, nav_col, 0.0f, 0.0f, 0.0f, 8.0f);
            for (i = 0u; i < (unsigned)LNV_GAL_PAGE_COUNT; ++i) {
                LnvNode b = {0u}, row = {0u}, bar = {0u}, ico = {0u}, lbl = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                    (void)lnv_node_set_length(ui, b, LNV_PROP_WIDTH, lnv_length_dp(138.0f));
                    (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, g_gal_pages[i].nav_label);
                    (void)lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, 2u); /* ghost */
                    (void)lnv_node_add_class(ui, b, "nav");
                    gal_set_padding(ui, b, 5.0f, 4.0f, 8.0f, 4.0f);
                    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
                        (void)lnv_node_set_length(ui, row, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
                        (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 7.0f);
                        (void)lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
                        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &bar) == LNV_OK) {
                            (void)lnv_node_set_length(ui, bar, LNV_PROP_WIDTH, lnv_length_dp(2.5f));
                            (void)lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(14.0f));
                            gal_set_border(ui, bar, lnv_color8(0u, 0u, 0u, 0u), 0.0f, 1.25f);
                            (void)lnv_node_append(ui, row, bar);
                            out_state->nav_bars[i] = bar;
                        }
                        if (lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK) {
                            (void)lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, g_gal_pages[i].icon_name);
                            (void)lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 14.0f);
                            (void)lnv_node_append(ui, row, ico);
                        }
                        lbl = gal_make_text(ui, g_gal_pages[i].nav_label, 12.5f);
                        if (lbl.id != 0u) {
                            (void)lnv_node_set_enum(ui, lbl, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE);
                            (void)lnv_node_set_enum(ui, lbl, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
                            (void)lnv_node_set_int(ui, lbl, LNV_PROP_MAX_LINES, 1);
                            (void)lnv_node_append(ui, row, lbl);
                        }
                        (void)lnv_node_append(ui, b, row);
                    }
                    (void)lnv_node_on(ui, b, LNV_UI_EVENT_CLICK, 0u, gal_on_nav_click, out_state, NULL);
                    (void)lnv_node_append(ui, nav_col, b);
                    out_state->nav_buttons[i] = b;
                }
            }
            /* The list is longer than a small window. */
            if (lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &nav_view) == LNV_OK) {
                (void)lnv_node_append(ui, sidebar, nav_view);
                (void)lnv_node_append(ui, nav_view, nav_col);
            } else {
                (void)lnv_node_append(ui, sidebar, nav_col);
            }
        }
    }

    /* Right scrollable content host. */
    r = lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &scroll);
    if (r != LNV_OK) {
        lnv_gallery_fini(out_state);
        return r;
    }
    (void)lnv_node_append(ui, dock, scroll);
    (void)lnv_node_set_enum(ui, scroll, LNV_PROP_DOCK_SIDE, 4u); /* fill */
    out_state->content_host = scroll;

    r = lnv_gallery_select_page(out_state, out_state->current_page);
    if (r != LNV_OK) {
        lnv_gallery_fini(out_state);
        return r;
    }
    return LNV_OK;
}

void lnv_gallery_fini(LnvGalleryState *st)
{
    if (st == NULL) return;
    gal_cleanup_overlays(st);
    gal_cleanup_pro_widgets(st);
    gal_cleanup_workbench(st);
    gal_cleanup_motion(st);
    if (st->ui != NULL && st->ext_list_view.id != 0u) {
        (void)lnv_list_view_set_model(st->ui, st->ext_list_view, NULL);
        st->ext_list_view.id = 0u;
    }
    gal_cleanup_3d(st);
    if (st->r2d != NULL && st->svg_image.id != 0u) {
        lnv_render2d_image_destroy(st->r2d, st->svg_image);
        st->svg_image.id = 0u;
    }
    if (st->owns_sample_image && st->r2d != NULL && st->sample_image.id != 0u) {
        lnv_render2d_image_destroy(st->r2d, st->sample_image);
        st->sample_image.id = 0u;
        st->owns_sample_image = false;
    }
}
