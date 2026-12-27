/*
 * Lunivect UI tests: text for the widgets of an application, in one style and in cells (RFC-0043 §17.5, §17.6).
 * SPDX-License-Identifier: MIT
 */
#include "widgets/picker_ui.h"
#include "test_color_fonts.h"

#include "lunivect/render2d_text.h"
#include "lunivect/ui_custom.h"

#include <math.h>

/* A family of four: one character of four people. */
#define GD_JOIN "\xE2\x80\x8D"
#define GD_FAMILY "\xF0\x9F\x91\xA9" GD_JOIN "\xF0\x9F\x91\xA9" GD_JOIN "\xF0\x9F\x91\xA7" GD_JOIN "\xF0\x9F\x91\xA6"

/* ==== Columns ================================================================================ */

static void test_grid_cell_width(void)
{
    static const struct {
        const char *text;
        uint32_t columns;
    } all[] = {
        {"", 0u},
        {"a", 1u},
        {"<=>", 3u},
        {"fi", 2u},
        {"\xC3\xA9", 1u},                                 /* e acute */
        {"e\xCC\x81", 1u},                                /* the same as two */
        {"e\xCC\x81\xCC\xA3z", 2u},                       /* and with a dot below */
        {"\xCC\x81", 0u},                                 /* alone it is over what was there before */
        {"\xE4\xB8\xAD\xE6\x96\x87", 4u},                 /* CJK */
        {"\xEF\xBC\xA1\xEF\xBD\xB1", 3u},                 /* fullwidth A, halfwidth katakana */
        {"\xED\x95\x9C\xEA\xB8\x80", 4u},                 /* Hangul */
        {"\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB", 2u},     /* a syllable as three letters */
        {"\xE3\x80\x80", 2u},                             /* ideographic space */
        {"\xF0\x9F\x98\x80", 2u},                         /* a face */
        {"\xE2\x9D\xA4", 1u},                             /* a heart as text */
        {"\xE2\x9D\xA4\xEF\xB8\x8F", 2u},                 /* and as an emoji */
        {"\xE2\x9D\xA4\xEF\xB8\x8F\xEF\xB8\x8F", 2u},     /* which it can say twice */
        {"1\xEF\xB8\x8F\xE2\x83\xA3", 2u},                /* a key */
        {"\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8", 2u},         /* a flag */
        {"\xF0\x9F\x87\xBA", 2u},                         /* half of one */
        {"\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", 2u}, /* two people who are one character */
        {"\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD", 2u},         /* with the color of a skin */
        {"\xE2\x94\x80\xE2\x94\x82", 2u},                 /* lines; ambiguous is narrow */
        {"\t\r\n\x1b\x7f", 0u},
        {"a\r\nb", 2u},
        {"\xE2\x80\x8B\xE2\x80\x8E\xEF\xBB\xBF", 0u},     /* nobody sees these */
        {"\xC2\xAD", 1u},                                 /* a soft hyphen is seen in a terminal */
        {"\xFF" "a", 2u},                                 /* not UTF-8: a replacement for it */
        {"\xE4\xB8", 1u},
        {"\xD8\xA7\xD9\x84", 2u},                         /* Arabic: a cell for each */
        {"\xEF\xBD\xB6\xEF\xBE\x9E", 2u},                 /* halfwidth ka with its voice mark */
        {"\xE3\x81\x8B\xE3\x82\x99", 2u},                 /* ka with a mark that combines */
        {"\xE0\xA4\x95\xE0\xA4\xBE", 2u},                 /* Devanagari: a vowel sign beside the letter */
        {"\xE0\xA4\x95\xE0\xA5\x81", 1u},                 /* and one below it */
        {"\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7", 2u},     /* two letters that are written as one */
        {"\xE0\xA6\x95\xE0\xA6\xBE", 1u},                 /* Bengali: beside it, but Unicode counts this one to the letter */
        {"\xE0\xAE\x95\xE0\xAE\xBE", 1u},                 /* Tamil, the same */
        {"\xE0\xAE\x95\xE0\xAE\xBF", 2u},                 /* and one that it does not */
        {"\xE0\xB8\x81\xE0\xB8\xB3", 2u},                 /* Thai */
        {"\xE0\xB8\x81\xE0\xB8\xB4", 1u},
        {"\xF0\x9F\x8F\xBD", 2u},                         /* the color of a skin, alone */
        {"\xE2\x9D\xA4\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x94\xA5", 2u}, /* a heart on fire */
        {"\xF0\x9F\x98\x80\xEF\xB8\x8F", 2u},             /* an emoji that is asked to be one */
        {"\xF3\xA0\x81\xA7", 0u},                         /* a tag, as in the flag of Scotland */
        {GD_FAMILY, 2u},                                  /* 25 bytes: more than are looked at first */
        {GD_FAMILY GD_FAMILY "a", 5u},
        {"\xE2\x80\xAA\xE2\x81\xA0\xEF\xBF\xB9", 0u},     /* nor these */
    };
    char longest[4u + 300u];
    size_t i, len = 0u;
    for (i = 0u; i < LNV_ARRAY_COUNT(all); ++i) {
        const uint32_t n = lnv_text_cell_width(all[i].text, strlen(all[i].text));
        if (n != all[i].columns) printf("number %u: %u columns, not %u\n", (unsigned)i, (unsigned)n, (unsigned)all[i].columns);
        LNV_CHECK_EQ_U64(n, all[i].columns);
    }
    LNV_CHECK_EQ_U64(lnv_text_cell_width(NULL, 5u), 0u);
    LNV_CHECK_EQ_U64(lnv_text_cell_width("\xE4\xB8\xAD\xE2\x9D\xA4\xEF\xB8\x8F", 6u), 3u); /* what comes after `len` does not count */
    LNV_CHECK_EQ_U64(lnv_text_cell_width("abc", 2u), 2u);
    LNV_CHECK_EQ_U64(lnv_text_cell_width("a\0b", 3u), 2u);
    LNV_CHECK_EQ_U64(lnv_text_cell_width("a\xE4\xB8\xAD\0b", SIZE_MAX), 3u); /* up to its end */
    LNV_CHECK_EQ_U64(lnv_text_cell_width("", SIZE_MAX), 0u);
    LNV_CHECK_EQ_U64(lnv_text_cell_width(NULL, SIZE_MAX), 0u);
    longest[len++] = 'x';
    while (len + 2u < sizeof(longest)) { /* a letter with 150 accents is one character, however long */
        memcpy(longest + len, "\xCC\x81", 2u);
        len += 2u;
    }
    longest[len++] = 'y';
    LNV_CHECK_EQ_U64(lnv_text_cell_width(longest, len), 2u);
}

/* ==== A widget that draws what the test says ================================================= */

typedef struct GdPiece_ {
    const char *text;
    uint32_t column, row, style;
    LnvColor8 color;
} GdPiece_;

static struct {
    LnvGlyphGrid *grid;
    LnvGlyphCell cell;
    LnvResult result;                 /* of the last lnv_glyph_grid_update */
    const GdPiece_ *pieces;
    uint32_t count;
    bool one_by_one;                  /* each character in a call of its own */
    bool by_layout;                   /* without the grid: a text layout for each character */
    bool fail_update;                 /* simulate OOM in lnv_glyph_grid_update so old grid stays */
    uint32_t columns;                 /* that the last call has said */
    float scale;
    uint8_t *fonts[2];                /* the collection reads from them */
} g_gd_;

static LnvMeasureResult gd_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    if (!g_gd_.fail_update) g_gd_.result = lnv_glyph_grid_update(self, &g_gd_.grid);
    g_gd_.cell = lnv_glyph_grid_cell(g_gd_.grid);
    m.size = lnv_vec2(c.max_width, c.max_height);
    m.baseline = NAN;
    return m;
}

/* One character as anybody would draw it who has only layouts: the reference. */
static void gd_reference_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvVec2 at, const char *text, size_t len, const GdPiece_ *p)
{
    LnvTextLayoutDesc d = lnv_text_layout_desc_default();
    LnvTextLayout *layout = NULL;
    LnvTextStyle st;
    LnvTextLine line;
    double room; /* pixels */
    LNV_CHECK_OK(lnv_node_text_style(self->ui, self->node, &st, NULL));
    if ((p->style & LNV_GLYPH_BOLD) != 0u) st.font.weight = 700u;
    if ((p->style & LNV_GLYPH_ITALIC) != 0u) st.font.style = LNV_FONT_STYLE_ITALIC;
    st.color = p->color;
    d.fonts = lnv_ui_fonts(self->ui);
    d.text = text;
    d.text_len = len;
    d.styles = &st;
    d.style_count = 1u;
    d.wrap = LNV_TEXT_WRAP_NONE;
    LNV_REQUIRE(lnv_text_layout_create(lnv_ui_text_engine(self->ui), &d, &layout) == LNV_OK);
    LNV_CHECK(lnv_text_layout_line(layout, 0u, &line));
    room = floor((double)(g_gd_.cell.width * g_gd_.scale) + 0.5) * (double)lnv_text_cell_width(text, len) - (double)line.width * (double)g_gd_.scale;
    if (fabs(room) >= 1.0) at.x += (float)(floor(room * 0.5 + 0.5) / (double)g_gd_.scale); /* in the middle, on a whole pixel */
    at.y += g_gd_.cell.baseline - line.baseline;
    lnv_canvas_draw_text_layout(canvas, layout, at);
    lnv_text_layout_destroy(layout);
}

static void gd_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    uint32_t i;
    LNV_UNUSED(bounds);
    for (i = 0u; i < g_gd_.count; ++i) {
        const GdPiece_ *p = &g_gd_.pieces[i];
        const size_t len = strlen(p->text);
        LnvVec2 at = lnv_vec2(4.0f + (float)p->column * g_gd_.cell.width, 4.0f + (float)p->row * g_gd_.cell.height);
        size_t from = 0u;
        if (!g_gd_.one_by_one && !g_gd_.by_layout) {
            g_gd_.columns = lnv_glyph_grid_draw(g_gd_.grid, canvas, at, p->text, i % 2u == 0u ? len : SIZE_MAX, p->color, p->style);
            LNV_CHECK_EQ_U64(g_gd_.columns, lnv_text_cell_width(p->text, len));
            continue;
        }
        while (from < len) {
            const size_t end = lnv_text_next_grapheme(p->text, len, from);
            const uint32_t columns = lnv_text_cell_width(p->text + from, end - from);
            if (g_gd_.by_layout) {
                if (columns > 0u) gd_reference_(self, canvas, at, p->text + from, end - from, p);
            } else {
                LNV_CHECK_EQ_U64(lnv_glyph_grid_draw(g_gd_.grid, canvas, at, p->text + from, end - from, p->color, p->style), columns);
            }
            at.x += (float)columns * g_gd_.cell.width;
            from = end;
        }
    }
}

static void gd_fini_(const LnvWidgetSelf *self)
{
    LNV_UNUSED(self);
    lnv_glyph_grid_destroy(g_gd_.grid);
    g_gd_.grid = NULL;
}

/* A widget of one font size in a UI with the fonts of the tests: one with ligatures, and one with faces for what that does not have. */
static bool gd_open_(PkUi *f, bool gpu, float font_size)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvFontSource src[2];
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    memset(&g_gd_, 0, sizeof(g_gd_));
    g_gd_.scale = 1.0f;
    memset(src, 0, sizeof(src));
    src[0].data = g_gd_.fonts[0] = lnv_build_synth_features_ttf("LnvFeatures", &src[0].data_size);
    src[1].data = g_gd_.fonts[1] = lnv_build_synth_emoji_pres_ttf("LnvFaces", false, &src[1].data_size);
    fcd.sources = src;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (!pk_open_fonts(f, gpu, &fcd)) {
        free(g_gd_.fonts[0]);
        free(g_gd_.fonts[1]);
        return false;
    }
    cb = lnv_widget_callbacks_init();
    cb.measure = gd_measure_;
    cb.draw = gd_draw_;
    cb.fini = gd_fini_;
    d.name = "GdView";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &d, &id));
    LNV_CHECK_OK(lnv_node_create(f->ui, id, &f->node));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->node, LNV_PROP_FONT_FAMILY, "LnvFeatures"));
    LNV_CHECK_OK(lnv_node_set_float(f->ui, f->node, LNV_PROP_FONT_SIZE, font_size));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->node));
    pk_step(f);
    LNV_CHECK_OK(g_gd_.result);
    LNV_CHECK(g_gd_.grid != NULL); /* or the tests would be skipped */
    return g_gd_.grid != NULL;
}

static void gd_close_(PkUi *f)
{
    pk_close(f);
    LNV_CHECK(g_gd_.grid == NULL);
    free(g_gd_.fonts[0]);
    free(g_gd_.fonts[1]);
}

static uint8_t *gd_picture_(PkUi *f, const GdPiece_ *pieces, uint32_t count)
{
    g_gd_.pieces = pieces;
    g_gd_.count = count;
    lnv_node_invalidate_render(f->ui, f->node);
    pk_step(f);
    pk_draw(f);
    return pk_pixels(f);
}

/* Pixels that differ, and how many of `a` are not the first one. */
static int gd_differ_(const uint8_t *a, const uint8_t *b, int *out_ink)
{
    uint32_t x, y, c;
    int n = 0;
    *out_ink = 0;
    for (y = 0u; y < PK_H_; ++y) {
        for (x = 0u; x < PK_W_; ++x) {
            const uint8_t *p = a + y * PK_PITCH_ + x * 4u, *q = b + y * PK_PITCH_ + x * 4u;
            bool other = false;
            for (c = 0u; c < 4u; ++c) other = other || abs((int)p[c] - (int)q[c]) > 2;
            n += other ? 1 : 0;
            *out_ink += memcmp(p, a, 4u) != 0 ? 1 : 0;
        }
    }
    return n;
}

#define GD_INK {200u, 30u, 60u, 255u}
#define GD_BLUE {20u, 40u, 220u, 255u}

/* ==== The cells ============================================================================== */

static bool gd_whole_(float dip, float scale)
{
    return fabs((double)dip * (double)scale - floor((double)dip * (double)scale + 0.5)) < 0.001;
}

static void test_grid_cells(void)
{
    static const float sizes[] = {13.0f, 14.0f, 20.0f, 9.5f}, scales[] = {1.0f, 1.25f, 1.5f, 2.0f};
    PkUi f;
    size_t i, k;
    if (!gd_open_(&f, false, 14.0f)) return;
    for (i = 0u; i < LNV_ARRAY_COUNT(sizes); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(scales); ++k) {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            const LnvGlyphCell *c = &g_gd_.cell;
            const float scale = scales[k];
            LnvWidgetSelf self;
            float widest = 0.0f;
            char ch;
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_FONT_SIZE, sizes[i]));
            f.t += LNV_NS_PER_MS;
            fi.time_ns = f.t;
            fi.width = fi.height = 400.0f;
            fi.content_scale = scale;
            LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(f.ui));
            LNV_CHECK(gd_whole_(c->width, scale) && gd_whole_(c->height, scale) && gd_whole_(c->baseline, scale) &&
                      gd_whole_(c->underline, scale) && gd_whole_(c->underline_height, scale));
            LNV_CHECK(c->baseline > 0.0f && c->baseline < c->height && c->underline > c->baseline && c->underline_height > 0.0f &&
                      c->underline + c->underline_height <= c->height + 0.001f);
            memset(&self, 0, sizeof(self));
            self.ui = f.ui;
            self.node = f.node;
            for (ch = ' '; ch <= '~'; ++ch) {
                LnvTextLayout *text = NULL;
                LnvTextMetrics m;
                LnvGlyphRun run;
                LNV_REQUIRE(lnv_widget_make_text(&self, &ch, 1u, 0.0f, 0.0f, &text) == LNV_OK);
                lnv_text_layout_metrics(text, &m);
                widest = fmaxf(widest, m.width);
                LNV_CHECK(m.height <= c->height + 0.011f && c->height < m.height + 1.0f / scale);
                if (lnv_text_layout_run(text, 0u, &run)) {
                    LnvFontMetrics fm;
                    lnv_font_face_metrics(run.face, run.size, &fm);
                    LNV_CHECK(fabsf(c->underline_height * scale - fmaxf(1.0f, floorf(fm.underline_thickness * scale + 0.5f))) < 0.01f);
                }
                { /* as much room above the text as below it */
                    LnvTextLine line;
                    LNV_CHECK(lnv_text_layout_line(text, 0u, &line));
                    LNV_CHECK(fabsf((c->baseline - line.ascent) - (c->height - c->baseline - line.descent)) * scale <= 1.02f);
                }
                lnv_text_layout_destroy(text);
            }
            LNV_CHECK(fabsf(widest - c->width) * scale <= 0.51f);
        }
    }
    gd_close_(&f);
}

/* It is made anew exactly when it has to be, and after an error it is what it was. */
static void test_grid_update(void)
{
    PkUi f;
    LnvWidgetSelf self;
    LnvGlyphGrid *was;
    LnvAllocStats before, after;
    LnvGlyphCell cell;
    LnvFontCollection *fonts;
    if (!gd_open_(&f, false, 14.0f)) return;
    was = g_gd_.grid;
    cell = g_gd_.cell;
    memset(&self, 0, sizeof(self));
    self.ui = f.ui;
    self.node = f.node;
    lnv_tracking_allocator_stats(&f.tr, &before);
    LNV_CHECK_OK(lnv_glyph_grid_update(&self, &g_gd_.grid));
    LNV_CHECK(g_gd_.grid == was);
    lnv_node_invalidate_layout(f.ui, f.node);
    pk_step(&f);
    lnv_tracking_allocator_stats(&f.tr, &after);
    LNV_CHECK(g_gd_.grid == was);
    LNV_CHECK_EQ_U64(after.live_count, before.live_count);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_FONT_SIZE, 28.0f));
    pk_step(&f);
    LNV_CHECK(g_gd_.cell.width > cell.width * 1.8f && g_gd_.cell.height > cell.height * 1.8f);
    /* other fonts, and the ones from before are gone */
    fonts = f.fc;
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui, NULL));
    lnv_font_collection_retain(fonts);
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui, fonts));
    lnv_font_collection_release(fonts);
    pk_step(&f);
    LNV_CHECK_OK(g_gd_.result);
    /* wrongly */
    was = g_gd_.grid;
    LNV_CHECK_EQ_INT(lnv_glyph_grid_update(NULL, &g_gd_.grid), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_glyph_grid_update(&self, NULL), LNV_ERR_INVALID_ARGUMENT);
    self.node.id = 0u;
    LNV_CHECK_EQ_INT(lnv_glyph_grid_update(&self, &g_gd_.grid), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(g_gd_.grid == was);
    cell = lnv_glyph_grid_cell(NULL);
    LNV_CHECK(cell.width == 0.0f && cell.height == 0.0f && cell.baseline == 0.0f);
    lnv_glyph_grid_destroy(NULL);
    gd_close_(&f);
    /* a UI without text */
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &f.node));
    self.ui = f.ui;
    self.node = f.node;
    was = NULL;
    LNV_CHECK_EQ_INT(lnv_glyph_grid_update(&self, &was), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(was == NULL);
    pk_close(&f);
}

/* ==== What is drawn ========================================================================== */

/* Whatever is drawn in one call looks like a layout for each character, one cell after the other. */
static void test_grid_draws(void)
{
    static const GdPiece_ pieces[] = {
        {"Hello, cells 0123456789", 0u, 0u, 0u, GD_INK},
        {"fi <=> office affix", 1u, 1u, 0u, GD_BLUE},                                      /* there is a ligature in the font */
        {"bold and fi", 0u, 2u, LNV_GLYPH_BOLD, GD_INK},
        {"italic, too", 12u, 2u, LNV_GLYPH_ITALIC, GD_INK},
        {"both", 24u, 2u, LNV_GLYPH_BOLD | LNV_GLYPH_ITALIC, GD_BLUE},
        {"\xE4\xB8\x80\xE4\xB8\x81|\xE6\x96\x87|", 3u, 3u, 0u, GD_INK},                    /* two cells each */
        {"e\xCC\x81|a\xCC\x81|\xC3\xA9|1|1\xEF\xB8\x8F\xE2\x83\xA3|1\xCC\x81|", 0u, 4u, 0u, GD_INK}, /* each its own "1" */
        {"\xF0\x9F\x98\x80|\xE2\x9D\xA4|\xF0\x9F\x98\x80", 2u, 5u, 0u, GD_BLUE},           /* from the other font */
        {"a\tb\x1b" "c\xE2\x80\x8B" "d", 0u, 6u, 0u, GD_INK},                              /* what nobody sees takes no cell */
        {"\xD7\x90\xD7\x91\xD7\x92 abc", 0u, 7u, 0u, GD_INK},                              /* Hebrew, from left to right */
        {GD_FAMILY "|" GD_FAMILY "\xF0\x9F\x98\x80|", 0u, 9u, 0u, GD_INK},                /* long characters */
        {"the quick brown fox jumps over the lazy dog and does so again and again and again and again, until there are more than 128 "
         "of these characters in one line, and that is now", 0u, 8u, 0u, GD_INK},
    };
    static const float scales[] = {1.5f, 1.75f, 1.0f};
    PkUi f;
    uint8_t *whole, *single, *layouts;
    int ink = 0;
    size_t i;
    if (!gd_open_(&f, true, 15.0f)) return;
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        f.scale = g_gd_.scale = scales[i];
        pk_step(&f);
        g_gd_.by_layout = false;
        whole = gd_picture_(&f, pieces, LNV_ARRAY_COUNT(pieces));
        g_gd_.by_layout = true;
        layouts = gd_picture_(&f, pieces, LNV_ARRAY_COUNT(pieces));
        LNV_REQUIRE(whole != NULL && layouts != NULL);
        /* A glyph is put on a quarter of a pixel; an accent that is between two of them can go to either. */
        LNV_CHECK(gd_differ_(whole, layouts, &ink) < 40);
        LNV_CHECK(ink > 3000);
        free(whole);
        free(layouts);
    }
    g_gd_.by_layout = false;
    whole = gd_picture_(&f, pieces, LNV_ARRAY_COUNT(pieces));
    LNV_CHECK_EQ_U64(g_gd_.columns, lnv_text_cell_width(pieces[LNV_ARRAY_COUNT(pieces) - 1u].text, strlen(pieces[LNV_ARRAY_COUNT(pieces) - 1u].text)));
    g_gd_.one_by_one = true;
    single = gd_picture_(&f, pieces, LNV_ARRAY_COUNT(pieces));
    g_gd_.by_layout = true;
    layouts = gd_picture_(&f, pieces, LNV_ARRAY_COUNT(pieces));
    LNV_REQUIRE(whole != NULL && single != NULL && layouts != NULL);
    LNV_CHECK_EQ_INT(gd_differ_(whole, single, &ink), 0);
    LNV_CHECK(ink > 3000);
    LNV_CHECK_EQ_INT(gd_differ_(whole, layouts, &ink), 0);
    free(single);
    free(layouts);
    /* each of them is there: without it the picture is another one */
    g_gd_.one_by_one = g_gd_.by_layout = false;
    for (i = 0u; i < LNV_ARRAY_COUNT(pieces); ++i) {
        GdPiece_ less[LNV_ARRAY_COUNT(pieces)];
        memcpy(less, pieces, sizeof(less));
        less[i].text = "";
        single = gd_picture_(&f, less, LNV_ARRAY_COUNT(pieces));
        LNV_REQUIRE(single != NULL);
        LNV_CHECK(gd_differ_(whole, single, &ink) > 20);
        free(single);
    }
    free(whole);
    { /* bold and italic can be told from the rest */
        GdPiece_ one = pieces[0];
        uint8_t *looks[4];
        size_t k;
        for (i = 0u; i < 4u; ++i) {
            one.style = (uint32_t)i;
            looks[i] = gd_picture_(&f, &one, 1u);
            LNV_REQUIRE(looks[i] != NULL);
            for (k = 0u; k < i; ++k) LNV_CHECK(gd_differ_(looks[i], looks[k], &ink) > 50);
        }
        one.style = 0xFFFFFFFCu | LNV_GLYPH_BOLD; /* bits that nobody knows yet */
        whole = gd_picture_(&f, &one, 1u);
        LNV_REQUIRE(whole != NULL);
        LNV_CHECK_EQ_INT(gd_differ_(whole, looks[LNV_GLYPH_BOLD], &ink), 0);
        free(whole);
        for (i = 0u; i < 4u; ++i) free(looks[i]);
    }
    /* wrongly, and nothing at all */
    LNV_CHECK_EQ_U64(lnv_glyph_grid_draw(NULL, NULL, lnv_vec2(0.0f, 0.0f), "a", 1u, pieces[0].color, 0u), 0u);
    LNV_CHECK_EQ_U64(lnv_glyph_grid_draw(g_gd_.grid, NULL, lnv_vec2(0.0f, 0.0f), "a", 1u, pieces[0].color, 0u), 0u);
    gd_close_(&f);
}

/* A grid that has been made for one widget and is brought up to date for another one belongs to that: what the first one looks like,
 * or whether it is still there, does not matter any more. */
static void test_grid_of_another_widget(void)
{
    static const GdPiece_ text = {"another", 0u, 0u, 0u, GD_INK};
    PkUi f;
    LnvWidgetSelf first;
    LnvGlyphGrid *moved = NULL;
    uint8_t *want, *got;
    int ink = 0;
    if (!gd_open_(&f, true, 15.0f)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    memset(&first, 0, sizeof(first));
    first.ui = f.ui;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &first.node));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, first.node, LNV_PROP_FONT_FAMILY, "LnvFeatures"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, first.node, LNV_PROP_FONT_SIZE, 15.0f));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), first.node));
    pk_step(&f);
    LNV_CHECK_OK(lnv_glyph_grid_update(&first, &moved));
    lnv_glyph_grid_destroy(g_gd_.grid);
    g_gd_.grid = moved;
    lnv_node_invalidate_layout(f.ui, f.node); /* the same font, the same size: the same key */
    pk_step(&f);
    lnv_node_destroy(f.ui, first.node);
    got = gd_picture_(&f, &text, 1u);
    lnv_glyph_grid_destroy(g_gd_.grid);
    g_gd_.grid = NULL;
    lnv_node_invalidate_layout(f.ui, f.node);
    pk_step(&f);
    want = gd_picture_(&f, &text, 1u);
    LNV_REQUIRE(want != NULL && got != NULL);
    LNV_CHECK_EQ_INT(gd_differ_(want, got, &ink), 0);
    LNV_CHECK(ink > 100);
    free(want);
    free(got);
    gd_close_(&f);
}

/* It keeps 4096 characters. With more it begins anew, also in the middle of a line, and nobody sees that. */
static void test_grid_begins_anew(void)
{
    static char many[4][5000u * 3u + 1u];
    GdPiece_ pieces[2];
    PkUi f;
    uint8_t *before, *after;
    LnvAllocStats full, again;
    int ink = 0;
    uint32_t i;
    if (!gd_open_(&f, true, 15.0f)) return;
    for (i = 0u; i < 20000u; ++i) (void)lnv_utf8_encode(0x4E00u + i, many[i / 5000u] + 3u * (i % 5000u));
    for (i = 0u; i < 4u; ++i) many[i][sizeof(many[i]) - 1u] = '\0';
    memset(pieces, 0, sizeof(pieces));
    pieces[0].text = "Hello \xE4\xB8\x81 cells";
    pieces[0].color = lnv_color8(200u, 30u, 60u, 255u);
    before = gd_picture_(&f, pieces, 1u);
    pieces[1] = pieces[0];
    pieces[1].text = many[0];
    pieces[1].row = 100u; /* nobody sees it */
    after = gd_picture_(&f, pieces, 2u);
    LNV_CHECK_EQ_U64(g_gd_.columns, 10000u);
    LNV_REQUIRE(before != NULL && after != NULL);
    LNV_CHECK_EQ_INT(gd_differ_(before, after, &ink), 0);
    LNV_CHECK(ink > 100);
    free(after);
    for (i = 1u; i < 4u; ++i) {
        pieces[1].text = many[i];
        after = gd_picture_(&f, pieces, 2u);
        LNV_REQUIRE(after != NULL);
        LNV_CHECK_EQ_INT(gd_differ_(before, after, &ink), 0);
        free(after);
    }
    lnv_tracking_allocator_stats(&f.tr, &full); /* and it does not grow for ever: what goes with it is not more than 4096 of them take */
    lnv_glyph_grid_destroy(g_gd_.grid);
    g_gd_.grid = NULL;
    lnv_tracking_allocator_stats(&f.tr, &again);
    LNV_CHECK(full.live_bytes - again.live_bytes < 600000u);
    free(before);
    gd_close_(&f);
}

/* What has been drawn is not laid out again. */
static void test_grid_keeps(void)
{
    static const char text[] = "Hello \xE4\xB8\x80\xE4\xB8\x81\xE6\x96\x87 e\xCC\x81 " GD_FAMILY;
    PkUi f;
    LnvAllocStats st[3];
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    int i, k;
    if (!gd_open_(&f, true, 15.0f)) return;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f.tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.0f;
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(f.r2d, &rt, &canvas) == LNV_OK);
    for (i = 0; i < 3; ++i) {
        lnv_tracking_allocator_stats(&f.tr, &st[i]);
        for (k = 0; k < 4 && i < 2; ++k) { /* each style by itself */
            (void)lnv_glyph_grid_draw(g_gd_.grid, canvas, lnv_vec2(4.0f, 3.0f), text, SIZE_MAX, lnv_color8(0u, 0u, 0u, 255u), (uint32_t)k);
        }
    }
    /* what comes after `len` does not count */
    LNV_CHECK_EQ_U64(lnv_glyph_grid_draw(g_gd_.grid, canvas, lnv_vec2(4.0f, 3.0f), "\xE4\xB8\xAD\xE2\x9D\xA4\xEF\xB8\x8F", 6u,
                                         lnv_color8(0u, 0u, 0u, 255u), 0u), 3u);
    LNV_CHECK(st[1].total_count - st[0].total_count > 40u);
    LNV_CHECK(st[2].total_count - st[1].total_count < 8u); /* the canvas may want some */
    (void)lnv_render2d_end(f.r2d, canvas, NULL);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    gd_close_(&f);
}

static void test_grid_out_of_memory(void)
{
    static const GdPiece_ piece = {"Hello \xE4\xB8\x81 e\xCC\x81 \xF0\x9F\x98\x80", 0u, 0u, 0u, GD_INK};
    PkUi f;
    LnvWidgetSelf self;
    int64_t step;
    int lost = 0;
    bool done = false;
    if (!gd_open_(&f, false, 15.0f)) return;
    memset(&self, 0, sizeof(self));
    self.ui = f.ui;
    self.node = f.node;
    for (step = 0; step < 100000 && !done; step += 1 + step / 16) { /* making it: a layout of 95 lines */
        LnvGlyphGrid *grid = NULL;
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.tr, step);
        r = lnv_glyph_grid_update(&self, &grid);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        LNV_CHECK(r == LNV_OK ? grid != NULL : (r == LNV_ERR_OUT_OF_MEMORY && grid == NULL));
        lost += r != LNV_OK ? 1 : 0;
        done = r == LNV_OK;
        lnv_glyph_grid_destroy(grid);
    }
    LNV_CHECK(done && lost > 3);
    gd_close_(&f);
    /* drawing: what there is no memory for is a gap, and it is there the next time */
    if (!gd_open_(&f, true, 15.0f)) return;
    {
        uint8_t *right = gd_picture_(&f, &piece, 1u), *picture;
        int ink = 0;
        LNV_REQUIRE(right != NULL);
        for (step = 0; step < 60; ++step) {
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_FONT_SIZE, 16.0f + (float)step * 0.01f)); /* nothing is known */
            pk_step(&f);
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_FONT_SIZE, 15.0f));
            lnv_node_invalidate_render(f.ui, f.node);
            pk_step(&f);
            {
                LnvRender2DTarget rt;
                LnvCanvas *canvas = NULL;
                memset(&rt, 0, sizeof(rt));
                rt.size = (uint32_t)sizeof(rt);
                rt.texture = f.tex;
                rt.load = LNV_GPU_LOAD_CLEAR;
                rt.content_scale = 1.0f;
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_render2d_begin(f.r2d, &rt, &canvas) == LNV_OK);
                lnv_tracking_allocator_fail_after(&f.tr, step);
                g_gd_.columns = lnv_glyph_grid_draw(g_gd_.grid, canvas, lnv_vec2(4.0f, 3.0f), piece.text, strlen(piece.text), piece.color, 0u);
                lnv_tracking_allocator_fail_after(&f.tr, -1);
                LNV_CHECK_EQ_U64(g_gd_.columns, 13u);
                (void)lnv_render2d_end(f.r2d, canvas, NULL);
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
            picture = gd_picture_(&f, &piece, 1u);
            LNV_REQUIRE(picture != NULL);
            LNV_CHECK_EQ_INT(gd_differ_(right, picture, &ink), 0);
            free(picture);
        }
        free(right);
    }
    gd_close_(&f);
}

/* ==== Text in one style ====================================================================== */

static void test_grid_make_text(void)
{
    PkUi f;
    LnvWidgetSelf self;
    LnvTextLayout *text = NULL;
    LnvTextMetrics m;
    LnvTextLine line;
    LnvGlyphRun run;
    float w;
    uint32_t i;
    if (!gd_open_(&f, false, 20.0f)) return;
    memset(&line, 0, sizeof(line));
    memset(&self, 0, sizeof(self));
    self.ui = f.ui;
    self.node = f.node;
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_FOREGROUND, lnv_color8(1u, 2u, 3u, 200u)));
    pk_step(&f);
    LNV_CHECK_OK(lnv_widget_make_text(&self, "one two three", SIZE_MAX, 0.0f, 0.0f, &text));
    lnv_text_layout_metrics(text, &m);
    w = m.width;
    LNV_CHECK(m.line_count == 1u && w > 0.0f);
    LNV_CHECK(lnv_text_layout_run(text, 0u, &run) && run.size == 20.0f && run.color.r == 1u && run.color.a == 200u);
    LNV_CHECK(run.face != NULL && strcmp(lnv_font_face_family(run.face), "LnvFeatures") == 0);
    lnv_text_layout_destroy(text);
    LNV_CHECK_OK(lnv_widget_make_text(&self, "one two three", SIZE_MAX, w * 0.7f, 33.0f, &text));
    lnv_text_layout_metrics(text, &m);
    LNV_CHECK(m.line_count == 2u && m.width <= w * 0.7f);
    LNV_CHECK_NEAR(m.height, 66.0f, 0.01f);
    lnv_text_layout_destroy(text);
    /* lines of one height, wherever they are */
    LNV_CHECK_OK(lnv_widget_make_text(&self, "a\nb\nc\nd", 7u, INFINITY, 56.0f / 3.0f, &text));
    for (i = 0u; i < 4u; ++i) {
        LnvTextLine first;
        LNV_CHECK(lnv_text_layout_line(text, 0u, &first) && lnv_text_layout_line(text, i, &line));
        LNV_CHECK_NEAR(line.baseline - first.baseline, (float)i * 56.0f / 3.0f, 0.001f);
    }
    lnv_text_layout_destroy(text);
    LNV_CHECK_OK(lnv_widget_make_text(&self, "abcdef", 2u, 0.0f, 0.0f, &text));
    LNV_CHECK(lnv_text_layout_line(text, 0u, &line) && line.end == 2u);
    lnv_text_layout_destroy(text);
    LNV_CHECK_OK(lnv_widget_make_text(&self, NULL, 0u, 0.0f, 0.0f, &text)); /* nothing is a text as well */
    LNV_CHECK(text != NULL);
    lnv_text_layout_destroy(text);
    text = (LnvTextLayout *)&f;
    LNV_CHECK_EQ_INT(lnv_widget_make_text(&self, NULL, 3u, 0.0f, 0.0f, &text), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(text == NULL);
    LNV_CHECK_EQ_INT(lnv_widget_make_text(&self, "a", 1u, -1.0f, 0.0f, &text), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_make_text(&self, "a", 1u, 0.0f, NAN, &text), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_make_text(NULL, "a", 1u, 0.0f, 0.0f, &text), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_make_text(&self, "a", 1u, 0.0f, 0.0f, NULL), LNV_ERR_INVALID_ARGUMENT);
    self.node.id = 0u;
    LNV_CHECK_EQ_INT(lnv_widget_make_text(&self, "a", 1u, 0.0f, 0.0f, &text), LNV_ERR_STALE_HANDLE);
    gd_close_(&f);
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &f.node));
    self.ui = f.ui;
    self.node = f.node;
    LNV_CHECK_EQ_INT(lnv_widget_make_text(&self, "a", 1u, 0.0f, 0.0f, &text), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(text == NULL);
    pk_close(&f);
}

/* KI-1268: LnvGlyphGrid must lay out uncached characters using its own retained g->fonts rather than
 * lnv_ui_fonts(ui), so switching and releasing UI fonts while keeping an existing grid never leaves a
 * dangling LnvFontFace* in g->faces. */
static void test_grid_font_swap_keeps_own_fonts(void)
{
    PkUi f;
    LnvFontSource src;
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    LnvFontCollection *fc2 = NULL;
    uint8_t *ttf2 = NULL;
    GdPiece_ piece;
    if (!gd_open_(&f, true, 16.0f)) return;
    memset(&src, 0, sizeof(src));
    src.data = ttf2 = lnv_build_synth_features_ttf("LnvFeatures", &src.data_size);
    LNV_REQUIRE(ttf2 != NULL);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(lnv_ui_text_engine(f.ui), &fcd, &fc2) == LNV_OK);

    /* Swap UI fonts to fc2 and drop caller's reference while keeping the existing grid
     * (e.g. lnv_glyph_grid_update failed under OOM and preserved *io_grid per ui_custom.h). */
    g_gd_.fail_update = true;
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui, fc2));
    lnv_font_collection_release(fc2);
    pk_step(&f);

    /* Draw an uncached glyph 'Z' using the existing grid (must lay out from grid->fonts, not fc2). */
    memset(&piece, 0, sizeof(piece));
    piece.text = "Z";
    piece.color = lnv_color8(20u, 30u, 40u, 255u);
    g_gd_.pieces = &piece;
    g_gd_.count = 1u;
    g_gd_.columns = 0u;
    pk_draw(&f);
    LNV_CHECK_EQ_U64(g_gd_.columns, 1u);

    /* Release fc2 by clearing UI fonts, re-arrange while still keeping the old grid, then draw 'Z' again. */
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui, NULL));
    pk_step(&f);
    g_gd_.columns = 0u;
    pk_draw(&f);
    LNV_CHECK_EQ_U64(g_gd_.columns, 1u);

    gd_close_(&f);
    free(ttf2);
}

LNV_TEST_SUITE(ui_grid) = {
    {"ui.grid.cell_width", test_grid_cell_width},
    {"ui.grid.cells", test_grid_cells},
    {"ui.grid.update", test_grid_update},
    {"ui.grid.draws", test_grid_draws},
    {"ui.grid.of_another_widget", test_grid_of_another_widget},
    {"ui.grid.begins_anew", test_grid_begins_anew},
    {"ui.grid.keeps", test_grid_keeps},
    {"ui.grid.out_of_memory", test_grid_out_of_memory},
    {"ui.grid.make_text", test_grid_make_text},
    {"ui.grid.font_swap_keeps_own_fonts", test_grid_font_swap_keeps_own_fonts},
};
LNV_TEST_SUITE_COUNT(ui_grid);
