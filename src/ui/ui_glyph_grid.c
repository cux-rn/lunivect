/*
 * Lunivect UI - text in cells for the widgets of an application (RFC-0043 §17.6): terminals, bytes, code. Each character is laid out
 * once, by itself, and its glyphs are kept; drawing puts them side by side. Only a program that calls lnv_glyph_grid_update has this.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lunivect/render2d_text.h"
#include "lunivect/ui_custom.h"

#include <math.h>
#include <string.h>

#define LNV_UIGRID_ASCII_FIRST_ 0x20u
#define LNV_UIGRID_ASCII_ 95u            /* U+0020 to U+007E */
#define LNV_UIGRID_STYLES_ 4u            /* LNV_GLYPH_BOLD | LNV_GLYPH_ITALIC */
#define LNV_UIGRID_MOST_ 4096u           /* characters that are kept; then it begins anew */
#define LNV_UIGRID_CLUSTER_MOST_ 256u    /* bytes; a character that is longer is taken for two */
#define LNV_UIGRID_BATCH_ 128u           /* glyphs that are drawn at once */

typedef struct LnvUiGridFont_ {
    const LnvFontFace *face;             /* of LnvGlyphGrid.fonts, or of what that falls back to */
    float size;
    uint32_t synthesis;
} LnvUiGridFont_;

typedef struct LnvUiGridGlyph_ {
    uint32_t id, font;                   /* font: index */
    LnvVec2 at;                          /* from the left edge of the cell and the baseline */
} LnvUiGridGlyph_;

typedef struct LnvUiGridChar_ {
    uint32_t text, len;                  /* in LnvGlyphGrid.texts */
    uint32_t first, count;               /* glyphs */
    uint32_t columns;
    uint32_t style;
} LnvUiGridChar_;

struct LnvGlyphGrid {
    const LnvAllocator *alloc;
    LnvUi *ui;
    LnvNode node;
    LnvFontCollection *fonts;            /* retained: the faces are in it. NULL: those of the system, which the engine keeps */
    uint64_t key;                        /* of lnv_node_text_style */
    double cell;                         /* the width in DIP, exactly: 1000 of them are still on a whole pixel */
    LnvGlyphCell size;
    uint32_t ascii[LNV_UIGRID_STYLES_][LNV_UIGRID_ASCII_]; /* index in `chars` + 1; 0: not yet */
    LnvHashMapU64 index;                 /* the others: a hash of the text and the style, to the index in `chars` */
    LnvVec chars, glyphs, faces;         /* LnvUiGridChar_, LnvUiGridGlyph_, LnvUiGridFont_ */
    LnvVec texts;                        /* char */
};

static void lnv_uigrid_forget_(LnvGlyphGrid *g)
{
    memset(g->ascii, 0, sizeof(g->ascii));
    lnv_hashmap_u64_clear(&g->index);
    g->chars.count = g->glyphs.count = g->faces.count = g->texts.count = 0u;
}

void lnv_glyph_grid_destroy(LnvGlyphGrid *grid)
{
    if (grid == NULL) return;
    lnv_hashmap_u64_destroy(&grid->index);
    lnv_vec_destroy(&grid->chars);
    lnv_vec_destroy(&grid->glyphs);
    lnv_vec_destroy(&grid->faces);
    lnv_vec_destroy(&grid->texts);
    lnv_font_collection_release(grid->fonts);
    lnv_free(grid->alloc, grid, sizeof(*grid), LNV_ALIGNOF(LnvGlyphGrid));
}

LnvGlyphCell lnv_glyph_grid_cell(const LnvGlyphGrid *grid)
{
    LnvGlyphCell none;
    memset(&none, 0, sizeof(none));
    return grid != NULL ? grid->size : none;
}

/* ==== The characters ========================================================================= */

/* Lay out `text` in the style of the widget, but for LNV_GLYPH_*, and from left to right.
 * Always use g->fonts so cached LnvFontFace* pointers stay backed by the collection `g` retains. */
static LnvResult lnv_uigrid_lay_out_(const LnvGlyphGrid *g, const char *text, size_t len, uint32_t style, LnvTextLayout **out_layout)
{
    LnvTextLayoutDesc d = lnv_text_layout_desc_default();
    LnvTextStyle st;
    const LnvResult r = lnv_node_text_style(g->ui, g->node, &st, NULL);
    if (r != LNV_OK) return r;
    if ((style & LNV_GLYPH_BOLD) != 0u) {
        const uint32_t weight = (st.font.weight != 0u ? st.font.weight : 400u) + 300u;
        st.font.weight = (uint16_t)(weight < 700u ? 700u : weight > 900u ? 900u : weight);
    }
    if ((style & LNV_GLYPH_ITALIC) != 0u) st.font.style = LNV_FONT_STYLE_ITALIC;
    d.fonts = g->fonts;
    d.text = text;
    d.text_len = len;
    d.styles = &st;
    d.style_count = 1u;
    d.wrap = LNV_TEXT_WRAP_NONE;
    d.direction = LNV_TEXT_DIRECTION_LTR;
    return lnv_text_layout_create(lnv_ui_text_engine(g->ui), &d, out_layout);
}

/* The index of the font of `run`; false: no memory. */
static bool lnv_uigrid_font_(LnvGlyphGrid *g, const LnvGlyphRun *run, uint32_t *out_index)
{
    LnvUiGridFont_ f;
    uint32_t i;
    for (i = 0u; i < (uint32_t)g->faces.count; ++i) {
        const LnvUiGridFont_ *have = LNV_VEC_AT(&g->faces, LnvUiGridFont_, i);
        if (have->face == run->face && have->size == run->size && have->synthesis == run->synthesis) break;
    }
    *out_index = i;
    if (i < (uint32_t)g->faces.count) return true;
    memset(&f, 0, sizeof(f));
    f.face = run->face;
    f.size = run->size;
    f.synthesis = run->synthesis;
    return lnv_vec_push(&g->faces, &f) == LNV_OK;
}

/* Lay out one character and keep it as the last one of `chars`. False: no memory, and nothing is kept. */
static bool lnv_uigrid_add_(LnvGlyphGrid *g, const char *text, size_t len, uint32_t style)
{
    const double scale = (double)lnv_node_content_scale(g->ui, g->node);
    LnvTextLayout *layout = NULL;
    LnvUiGridChar_ c;
    LnvTextLine line;
    LnvGlyphRun run;
    double room, x = 0.0;
    uint32_t i, k;
    bool ok = true;
    memset(&c, 0, sizeof(c));
    c.text = (uint32_t)g->texts.count;
    c.len = (uint32_t)len;
    c.first = (uint32_t)g->glyphs.count;
    c.columns = lnv_text_cell_width(text, len);
    c.style = style;
    if (c.columns > 0u) {
        if (lnv_uigrid_lay_out_(g, text, len, style, &layout) != LNV_OK) return false;
        if (lnv_text_layout_line(layout, 0u, &line)) {
            /* In the middle, if it comes from a font with other widths; that of the cells is as wide as they are, but for rounding. */
            room = (double)c.columns * g->cell - (double)line.width;
            if (fabs(room) * scale >= 1.0) x = floor(room * 0.5 * scale + 0.5) / scale;
            for (i = 0u; ok && lnv_text_layout_run(layout, i, &run); ++i) {
                LnvUiGridGlyph_ glyph;
                memset(&glyph, 0, sizeof(glyph));
                ok = lnv_uigrid_font_(g, &run, &glyph.font);
                for (k = 0u; ok && k < run.glyph_count; ++k) {
                    glyph.id = run.glyphs[k];
                    glyph.at = lnv_vec2(run.positions[k].x - line.x + (float)x, run.positions[k].y - line.baseline);
                    ok = lnv_vec_push(&g->glyphs, &glyph) == LNV_OK;
                }
            }
        }
        lnv_text_layout_destroy(layout);
    }
    c.count = (uint32_t)g->glyphs.count - c.first;
    for (i = 0u; ok && i < c.len; ++i) ok = lnv_vec_push(&g->texts, &text[i]) == LNV_OK;
    ok = ok && lnv_vec_push(&g->chars, &c) == LNV_OK;
    if (!ok) {
        g->glyphs.count = c.first;
        g->texts.count = c.text;
    }
    return ok;
}

/* The character `text`, which has been laid out before or is now; NULL: no memory. Valid until the next one is asked for. */
static const LnvUiGridChar_ *lnv_uigrid_char_(LnvGlyphGrid *g, const char *text, size_t len, uint32_t style)
{
    const uint32_t ascii = len == 1u ? (uint32_t)(uint8_t)text[0] - LNV_UIGRID_ASCII_FIRST_ : LNV_UIGRID_ASCII_;
    uint64_t hash = 0u, at = 0u;
    if (ascii < LNV_UIGRID_ASCII_) {
        at = g->ascii[style][ascii];
        if (at != 0u) return LNV_VEC_AT(&g->chars, LnvUiGridChar_, at - 1u);
    } else {
        const LnvUiGridChar_ *c;
        hash = lnv_hash_bytes(text, len, (uint64_t)style + 1u);
        if (lnv_hashmap_u64_get(&g->index, hash, &at)) {
            c = LNV_VEC_AT(&g->chars, LnvUiGridChar_, at);
            if (c->len == len && c->style == style && memcmp(LNV_VEC_AT(&g->texts, char, c->text), text, len) == 0) return c;
        }
    }
    if (g->chars.count >= LNV_UIGRID_MOST_) lnv_uigrid_forget_(g);
    if (!lnv_uigrid_add_(g, text, len, style)) return NULL;
    at = (uint64_t)g->chars.count - 1u;
    if (ascii < LNV_UIGRID_ASCII_) g->ascii[style][ascii] = (uint32_t)at + 1u;
    else (void)lnv_hashmap_u64_set(&g->index, hash, at); /* without memory it is laid out again the next time */
    return LNV_VEC_AT(&g->chars, LnvUiGridChar_, at);
}

/* ==== The cells ============================================================================== */

/* How large the cells are: as wide as the widest character of ASCII, as high as the font wants a line. */
static LnvResult lnv_uigrid_measure_(LnvGlyphGrid *g)
{
    const double scale = (double)lnv_node_content_scale(g->ui, g->node);
    LnvTextLayout *layout = NULL;
    LnvFontMetrics fm;
    LnvTextMetrics all;
    LnvTextLine line;
    LnvGlyphRun run;
    char text[LNV_UIGRID_ASCII_ * 2u];
    double width, height, baseline, thick, under;
    uint32_t i;
    LnvResult r;
    for (i = 0u; i < LNV_UIGRID_ASCII_; ++i) { /* each on a line of its own, and '0' on the first one */
        const uint32_t c = LNV_UIGRID_ASCII_FIRST_ + i;
        text[2u * i] = (char)(c == LNV_UIGRID_ASCII_FIRST_ ? '0' : c == '0' ? ' ' : (char)c);
        text[2u * i + 1u] = '\n';
    }
    r = lnv_uigrid_lay_out_(g, text, sizeof(text), 0u, &layout);
    if (r != LNV_OK) return r;
    lnv_text_layout_metrics(layout, &all);
    memset(&line, 0, sizeof(line));
    memset(&fm, 0, sizeof(fm));
    (void)lnv_text_layout_line(layout, 0u, &line);
    if (lnv_text_layout_run(layout, 0u, &run)) lnv_font_face_metrics(run.face, run.size, &fm);
    lnv_text_layout_destroy(layout);
    width = fmax(1.0, floor((double)all.width * scale + 0.5));
    height = fmax(1.0, ceil(((double)line.ascent + (double)line.descent + (double)line.gap) * scale - 0.01));
    baseline = floor((height + ((double)line.ascent - (double)line.descent) * scale) * 0.5 + 0.5);
    thick = fmax(1.0, floor((double)fm.underline_thickness * scale + 0.5));
    under = fmin(floor(baseline - (double)fm.underline_position * scale + 0.5), height - thick);
    g->cell = width / scale;
    g->size.width = (float)(width / scale);
    g->size.height = (float)(height / scale);
    g->size.baseline = (float)(baseline / scale);
    g->size.underline = (float)(fmax(0.0, under) / scale);
    g->size.underline_height = (float)(thick / scale);
    return LNV_OK;
}

LnvResult lnv_glyph_grid_update(const LnvWidgetSelf *self, LnvGlyphGrid **io_grid)
{
    const LnvAllocator *alloc;
    LnvGlyphGrid *g;
    LnvTextStyle style;
    uint64_t key = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(self != NULL && self->ui != NULL && io_grid != NULL);
    r = lnv_node_text_style(self->ui, self->node, &style, &key);
    if (r != LNV_OK) return r;
    if (*io_grid != NULL && (*io_grid)->key == key && (*io_grid)->node.id == self->node.id) return LNV_OK;
    if (lnv_ui_text_engine(self->ui) == NULL) {
        return lnv_ui_fail_(self->ui, LNV_ERR_UNSUPPORTED, "lnv_glyph_grid_update: the UI has no text engine (LnvUiDesc.text)");
    }
    alloc = self->ui->alloc;
    g = (LnvGlyphGrid *)lnv_alloc(alloc, sizeof(*g), LNV_ALIGNOF(LnvGlyphGrid));
    if (g == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(g, 0, sizeof(*g));
    g->alloc = alloc;
    g->ui = self->ui;
    g->node = self->node;
    g->key = key;
    g->fonts = lnv_ui_fonts(self->ui);
    lnv_font_collection_retain(g->fonts);
    lnv_hashmap_u64_init(&g->index, alloc);
    lnv_vec_init(&g->chars, alloc, sizeof(LnvUiGridChar_), LNV_ALIGNOF(LnvUiGridChar_));
    lnv_vec_init(&g->glyphs, alloc, sizeof(LnvUiGridGlyph_), LNV_ALIGNOF(LnvUiGridGlyph_));
    lnv_vec_init(&g->faces, alloc, sizeof(LnvUiGridFont_), LNV_ALIGNOF(LnvUiGridFont_));
    lnv_vec_init(&g->texts, alloc, sizeof(char), 1u);
    r = lnv_uigrid_measure_(g);
    if (r != LNV_OK) {
        lnv_glyph_grid_destroy(g);
        return r;
    }
    lnv_glyph_grid_destroy(*io_grid);
    *io_grid = g;
    return LNV_OK;
}

/* ==== Drawing ================================================================================ */

/* The end of the character that begins at `from`. */
static size_t lnv_uigrid_end_(const char *utf8, size_t len, size_t from)
{
    size_t most = 16u; /* enough for nearly all: finding the end takes the longer the more is looked at */
    for (;;) {
        size_t n = len - from, end;
        if (n > most) {
            n = most;
            while (n > 1u && ((uint8_t)utf8[from + n] & 0xC0u) == 0x80u) --n;
        }
        end = lnv_text_next_grapheme(utf8 + from, n, 0u);
        if (end < n || n == len - from || most >= LNV_UIGRID_CLUSTER_MOST_) return from + end;
        most = LNV_UIGRID_CLUSTER_MOST_;
    }
}

uint32_t lnv_glyph_grid_draw(LnvGlyphGrid *grid, LnvCanvas *canvas, LnvVec2 at, const char *utf8, size_t len, LnvColor8 color, uint32_t style)
{
    uint32_t ids[LNV_UIGRID_BATCH_];
    LnvVec2 positions[LNV_UIGRID_BATCH_];
    LnvGlyphRun run;
    LnvTextEngine *engine;
    LnvVec2 origin;
    uint32_t columns = 0u;
    size_t from = 0u;
    if (grid == NULL || canvas == NULL || utf8 == NULL) return 0u;
    engine = lnv_ui_text_engine(grid->ui);
    if (engine == NULL) return 0u;
    if (len == SIZE_MAX) len = strlen(utf8);
    memset(&run, 0, sizeof(run));
    run.color = color;
    run.glyphs = ids;
    run.positions = positions;
    origin = lnv_vec2(at.x, at.y + grid->size.baseline);
    while (from < len) {
        const LnvUiGridChar_ *c;
        size_t end = from + 1u;
        float x;
        uint32_t i;
        if (end < len && (((uint8_t)utf8[from] | (uint8_t)utf8[end]) >= 0x80u || utf8[from] == '\r')) {
            end = lnv_uigrid_end_(utf8, len, from);
        }
        c = lnv_uigrid_char_(grid, utf8 + from, end - from, style & (LNV_UIGRID_STYLES_ - 1u));
        if (c == NULL) { /* no memory: a gap */
            columns += lnv_text_cell_width(utf8 + from, end - from);
            from = end;
            continue;
        }
        x = (float)((double)columns * grid->cell);
        for (i = 0u; i < c->count; ++i) {
            const LnvUiGridGlyph_ *glyph = LNV_VEC_AT(&grid->glyphs, LnvUiGridGlyph_, c->first + i);
            const LnvUiGridFont_ *font = LNV_VEC_AT(&grid->faces, LnvUiGridFont_, glyph->font);
            if (run.glyph_count == LNV_UIGRID_BATCH_ ||
                (run.glyph_count > 0u && (font->face != run.face || font->size != run.size || font->synthesis != run.synthesis))) {
                lnv_canvas_draw_glyph_run(canvas, engine, &run, origin);
                run.glyph_count = 0u;
            }
            run.face = font->face;
            run.size = font->size;
            run.synthesis = font->synthesis;
            ids[run.glyph_count] = glyph->id;
            positions[run.glyph_count++] = lnv_vec2(x + glyph->at.x, glyph->at.y);
        }
        columns += c->columns;
        from = end;
    }
    if (run.glyph_count > 0u) lnv_canvas_draw_glyph_run(canvas, engine, &run, origin);
    return columns;
}
