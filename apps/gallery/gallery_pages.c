/*
 * Lunivect Gallery v1 - shared UI shell and showcase page builders (T2-GAL-01).
 * SPDX-License-Identifier: MIT
 */
#include "gallery_pages.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct GalPageInfo {
    LnvGalleryPageId id;
    const char *slug;
    const char *title;
    const char *nav_label;
} GalPageInfo;

static const GalPageInfo g_gal_pages[LNV_GAL_PAGE_COUNT] = {
    {LNV_GAL_PAGE_OVERVIEW, "overview", "Overview & Layout Containers", "Overview"},
    {LNV_GAL_PAGE_BUTTONS, "buttons", "Buttons, Text & Icons", "Buttons & Text"},
    {LNV_GAL_PAGE_SELECTION, "selection", "CheckBox, RadioButton & Switch", "Selection"},
    {LNV_GAL_PAGE_RANGE, "range", "Slider & ProgressBar", "Slider & Progress"},
    {LNV_GAL_PAGE_INPUT, "input", "TextField & Tooltip", "Input & Tooltip"},
    {LNV_GAL_PAGE_MEDIA, "media", "Image & Canvas", "Image & Canvas"},
    {LNV_GAL_PAGE_TEXT, "text", "Text Multi-Script Showcase", "Multi-Script Text"},
    {LNV_GAL_PAGE_DPI_THEME, "dpi_theme", "DPI, Density & Themes", "DPI & Themes"},
    {LNV_GAL_PAGE_EXTENDED, "extended", "ListView & SplitView", "List & Split"},
    {LNV_GAL_PAGE_OVERLAYS_TABS, "overlays", "TabView, Menu & Dialog", "Tabs & Overlays"},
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
            (void)lnv_node_set_enum(ui, top, LNV_PROP_H_ALIGN, 2u); /* end */
            (void)lnv_node_set_enum(ui, top, LNV_PROP_V_ALIGN, 2u); /* end */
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
                (void)lnv_node_set_enum(ui, inner, LNV_PROP_CROSS_ALIGN, 1u);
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
        (void)lnv_node_set_enum(ui, ell, LNV_PROP_TEXT_OVERFLOW, 1u); /* ellipsis */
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
    (void)lnv_node_append(ui, c_body, st->range_readout);

    if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl) == LNV_OK) {
        (void)lnv_node_set_length(ui, sl, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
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
            (void)lnv_node_set_float(ui, sl_dis, LNV_PROP_VALUE, 35.0f);
            (void)lnv_node_set_bool(ui, sl_dis, LNV_PROP_ENABLED, false);
            (void)lnv_node_append(ui, row, sl_dis);
        }
        if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl_v) == LNV_OK) {
            (void)lnv_node_set_enum(ui, sl_v, LNV_PROP_ORIENTATION, 1u); /* vertical */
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
        (void)lnv_node_append(ui, c_body, pb1);
        st->range_progress = pb1;
    }
    if (lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb2) == LNV_OK) {
        (void)lnv_node_set_length(ui, pb2, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_float(ui, pb2, LNV_PROP_VALUE, 100.0f);
        (void)lnv_node_append(ui, c_body, pb2);
    }
    if (lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb3) == LNV_OK) {
        (void)lnv_node_set_length(ui, pb3, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_bool(ui, pb3, LNV_PROP_INDETERMINATE, true);
        (void)lnv_node_append(ui, c_body, pb3);
    }
}

static void gal_build_input_page(LnvGalleryState *st, LnvNode page)
{
    LnvUi *ui = st->ui;
    LnvNode c_body = {0u}, tf = {0u}, row = {0u}, tt = {0u};

    (void)lnv_node_append(ui, page, gal_make_card(ui, "TextField States (Normal / Placeholder / Password / Invalid / ReadOnly / Disabled)", &c_body));

    if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
        (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
        (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Editable text with IME & Undo");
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
            (void)lnv_node_set_bool(ui, tf, LNV_PROP_PASSWORD, true);
            (void)lnv_node_append(ui, row, tf);
        }
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
            (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(176.0f));
            (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Invalid value");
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
            (void)lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, true);
            (void)lnv_node_append(ui, row, tf);
        }
        if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK) {
            (void)lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(176.0f));
            (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Disabled field");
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
    (void)lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, 1u);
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
        (void)lnv_node_set_enum(ui, bar, LNV_PROP_CROSS_ALIGN, 1u);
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
                (void)lnv_node_set_enum(ui, drow, LNV_PROP_MAIN_ALIGN, 2u); /* end */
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
                    (void)lnv_node_set_length(ui, s1, LNV_PROP_WIDTH, lnv_length_dp(260.0f));
                    (void)lnv_node_append(ui, col1, s1);
                }
                if (lnv_node_create(ui, LNV_WIDGET_SLIDER, &s2) == LNV_OK) {
                    (void)lnv_node_set_float(ui, s2, LNV_PROP_VALUE, 0.45f);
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

static void gal_sync_toolbar_variants(LnvGalleryState *st)
{
    unsigned i;
    for (i = 0u; i < (unsigned)LNV_GAL_PAGE_COUNT; ++i) {
        if (st->nav_buttons[i].id != 0u) {
            (void)lnv_node_set_enum(st->ui, st->nav_buttons[i], LNV_PROP_VARIANT,
                                    (i == (unsigned)st->current_page) ? 0u : 2u);
        }
    }
    for (i = 0u; i < 3u; ++i) {
        if (st->theme_buttons[i].id != 0u) {
            (void)lnv_node_set_enum(st->ui, st->theme_buttons[i], LNV_PROP_VARIANT,
                                    (i == (unsigned)st->current_theme) ? 0u : 1u);
        }
        if (st->density_buttons[i].id != 0u) {
            (void)lnv_node_set_enum(st->ui, st->density_buttons[i], LNV_PROP_VARIANT,
                                    (i == (unsigned)st->current_density) ? 0u : 1u);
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

    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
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
            (void)lnv_node_set_float(ui, toolbar, LNV_PROP_GAP, 6.0f);
            (void)lnv_node_set_enum(ui, toolbar, LNV_PROP_CROSS_ALIGN, 1u);
            (void)lnv_node_append(ui, toolbar,
                                  gal_make_text(ui,
                                                out_state->opts.window_title != NULL ? out_state->opts.window_title
                                                                                     : "Lunivect Gallery v1",
                                                13.0f));

            for (i = 0u; i < 3u; ++i) {
                LnvNode b = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                    (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, t_labels[i]);
                    (void)lnv_node_on(ui, b, LNV_UI_EVENT_CLICK, 0u, gal_on_theme_click, out_state, NULL);
                    (void)lnv_node_append(ui, toolbar, b);
                    out_state->theme_buttons[i] = b;
                }
            }
            for (i = 0u; i < 3u; ++i) {
                LnvNode b = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                    (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, d_labels[i]);
                    (void)lnv_node_on(ui, b, LNV_UI_EVENT_CLICK, 0u, gal_on_density_click, out_state, NULL);
                    (void)lnv_node_append(ui, toolbar, b);
                    out_state->density_buttons[i] = b;
                }
            }
            if (out_state->opts.show_new_window_button) {
                LnvNode nw = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &nw) == LNV_OK) {
                    (void)lnv_node_set_string(ui, nw, LNV_PROP_TEXT, "+ Window");
                    (void)lnv_node_on(ui, nw, LNV_UI_EVENT_CLICK, 0u, gal_on_new_window_click, out_state, NULL);
                    (void)lnv_node_append(ui, toolbar, nw);
                }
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

    /* Left navigation sidebar. */
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, &sidebar) == LNV_OK) {
        LnvNode nav_col = {0u};
        (void)lnv_node_append(ui, dock, sidebar);
        (void)lnv_node_set_enum(ui, sidebar, LNV_PROP_DOCK_SIDE, 0u); /* left */
        (void)lnv_node_set_length(ui, sidebar, LNV_PROP_WIDTH, lnv_length_dp(164.0f));
        gal_set_padding(ui, sidebar, 6.0f, 8.0f, 6.0f, 8.0f);
        gal_set_border(ui, sidebar, lnv_color8(148u, 163u, 184u, 80u), 1.0f, 0.0f);
        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &nav_col) == LNV_OK) {
            (void)lnv_node_set_float(ui, nav_col, LNV_PROP_GAP, 4.0f);
            for (i = 0u; i < (unsigned)LNV_GAL_PAGE_COUNT; ++i) {
                LnvNode b = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK) {
                    (void)lnv_node_set_length(ui, b, LNV_PROP_WIDTH, lnv_length_dp(150.0f));
                    (void)lnv_node_set_string(ui, b, LNV_PROP_TEXT, g_gal_pages[i].nav_label);
                    (void)lnv_node_on(ui, b, LNV_UI_EVENT_CLICK, 0u, gal_on_nav_click, out_state, NULL);
                    (void)lnv_node_append(ui, nav_col, b);
                    out_state->nav_buttons[i] = b;
                }
            }
            (void)lnv_node_append(ui, sidebar, nav_col);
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
    if (st->ui != NULL && st->ext_list_view.id != 0u) {
        (void)lnv_list_view_set_model(st->ui, st->ext_list_view, NULL);
        st->ext_list_view.id = 0u;
    }
    if (st->owns_sample_image && st->r2d != NULL && st->sample_image.id != 0u) {
        lnv_render2d_image_destroy(st->r2d, st->sample_image);
        st->sample_image.id = 0u;
        st->owns_sample_image = false;
    }
}
