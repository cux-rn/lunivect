/*
 * Lunivect Text - font management, shaping, layout, navigation and rasterization (RFC-0008).
 * SPDX-License-Identifier: MIT
 *
 * Depends on Lunivect::Core (and optionally Lunivect::Image for CBDT/sbix bitmap color glyphs).
 * Every byte offset is a UTF-8 byte offset.
 * @stability stable
 */
#ifndef LUNIVECT_TEXT_H
#define LUNIVECT_TEXT_H

#include "lunivect/core.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== Engine and font collections ============================================================= */

typedef struct LnvTextEngine LnvTextEngine;
typedef struct LnvFontCollection LnvFontCollection;
typedef struct LnvFontFace LnvFontFace;

typedef struct LnvTextEngineDesc {
    uint32_t size;                   /* = sizeof(LnvTextEngineDesc) */
    const char *default_lang;        /* BCP-47; NULL = the system UI language */
    uint32_t shaping_cache_bytes;    /* 0 = 4 MiB (Text §8) */
    uint32_t fallback_cache_entries; /* 0 = 4096 (ADR-0005 decision 11); at most 1048576 */
    uint32_t flags;                  /* LNV_TEXT_ENGINE_* */
} LnvTextEngineDesc;

LNV_INLINE LnvTextEngineDesc lnv_text_engine_desc_default(void)
{
    LnvTextEngineDesc d;
    d.size = (uint32_t)sizeof(LnvTextEngineDesc);
    d.default_lang = NULL;
    d.shaping_cache_bytes = 0u;
    d.fallback_cache_entries = 0u;
    d.flags = 0u;
    return d;
}

#define LNV_TEXT_ENGINE_REPORT_MISSING 0x1u   /* log every code point no font covers (debugging) */

/**
 * Create a text engine: FreeType, the caches, and the default font collection (system fonts).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns the engine; destroy after every layout and collection made from it.
 * @thread owner thread of `ctx`
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_text_engine_create(LnvContext *ctx, const LnvTextEngineDesc *desc, LnvTextEngine **out_engine);

/**
 * Destroy a text engine. Accepts NULL.
 * @return void.
 * @ownership Releases the engine owned by the caller.
 * @thread owner thread of the engine
 * @stability stable
 */
LNV_API void lnv_text_engine_destroy(LnvTextEngine *engine);

/**
 * Return the engine's immutable collection of system fonts (borrowed; retain to keep it past
 * the engine call).
 * @return Borrowed pointer to the system font collection, or NULL for NULL engine.
 * @ownership Borrowed from `engine`; call lnv_font_collection_retain to take a reference.
 * @thread any
 * @stability stable
 */
LNV_API LnvFontCollection *lnv_text_engine_system_fonts(LnvTextEngine *engine);

/**
 * Return the context that `engine` was created with (borrowed).
 * @return Borrowed context pointer, or NULL for NULL engine.
 * @ownership Borrowed from `engine`.
 * @thread any
 * @stability stable
 */
LNV_API LnvContext *lnv_text_engine_context(const LnvTextEngine *engine);

typedef struct LnvFontSource {
    const char *path;                /* font file (TTF, OTF, TTC); or NULL with data */
    const void *data;                /* font data in memory, borrowed: valid until the collection is released */
    size_t data_size;
} LnvFontSource;

typedef struct LnvFontCollectionDesc {
    uint32_t size;                   /* = sizeof(LnvFontCollectionDesc) */
    const LnvFontSource *sources;    /* the application's fonts; searched before the system fonts */
    uint32_t source_count;
    uint32_t flags;                  /* LNV_FONT_COLLECTION_* */
} LnvFontCollectionDesc;

LNV_INLINE LnvFontCollectionDesc lnv_font_collection_desc_default(void)
{
    LnvFontCollectionDesc d;
    d.size = (uint32_t)sizeof(LnvFontCollectionDesc);
    d.sources = NULL;
    d.source_count = 0u;
    d.flags = 0u;
    return d;
}

#define LNV_FONT_COLLECTION_NO_SYSTEM 0x1u   /* only `sources`: no system fonts, no system fallback */
/** Fonts of the system that the collection loads go when it goes (for previews); otherwise the engine keeps them.
 * @stability experimental */
#define LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS 0x2u

#define LNV_TEXT_MAX_FONT_BYTES (256u << 20)   /* per font file or blob; untrusted input */

/**
 * Create an immutable font collection. Application sources in `desc->sources` are validated
 * immediately (rejecting corrupt or oversized fonts); system fonts are parsed lazily on first use.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_IO, LNV_ERR_INVALID_DATA (not a
 *         font, or a table FreeType or HarfBuzz rejects), LNV_ERR_LIMIT_EXCEEDED (above
 *         LNV_TEXT_MAX_FONT_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Starts with one reference; release with lnv_font_collection_release.
 * @thread owner thread of the engine
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_font_collection_create(LnvTextEngine *engine, const LnvFontCollectionDesc *desc,
                                                            LnvFontCollection **out_collection);

/**
 * Increment the reference count of `collection`. Accepts NULL.
 * @return void.
 * @ownership Caller acquires an additional reference to release later.
 * @thread any
 * @stability stable
 */
LNV_API void lnv_font_collection_retain(LnvFontCollection *collection);

/**
 * Decrement the reference count of `collection` and free it when the last reference is released.
 * Accepts NULL.
 * @return void.
 * @ownership Releases one caller reference.
 * @thread any
 * @stability stable
 */
LNV_API void lnv_font_collection_release(LnvFontCollection *collection);

/* ==== Lists of font families (RFC-0041 section 9.1; @stability experimental) ================== */

typedef struct LnvFontFamilyList LnvFontFamilyList;

typedef uint32_t LnvFontFamilyFlags;
#define LNV_FONT_FAMILY_APP 0x1u     /* from the sources of the collection, not of the system */

/** One font family. @stability experimental */
typedef struct LnvFontFamilyInfo {
    uint32_t size;                   /* = sizeof(LnvFontFamilyInfo) */
    LnvFontFamilyFlags flags;
    const char *name;                /* to store and to pass as a font family; does not depend on the language */
    const char *local_name;          /* to show; the same as `name` if the font has none in the language */
} LnvFontFamilyInfo;

/** @thread any-thread @ownership None. @return A zeroed LnvFontFamilyInfo with `size` set. @stability experimental */
LNV_INLINE LnvFontFamilyInfo lnv_font_family_info_default(void)
{
    LnvFontFamilyInfo d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * List the font families that `collection` can use: those of its sources first, then those of the system, each part sorted
 * by the name to show, every name once. It does not load the fonts of the system. Names of more than 127 bytes and what
 * comes after 65536 families are left out.
 * @param lang BCP 47 language of `local_name`; NULL: the default language of the engine.
 * @return LNV_OK (also if there are none), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the system does not
 *         say which fonts it has).
 * @ownership Caller owns `*out_list`; destroy with lnv_font_family_list_destroy. It does not refer to `collection`.
 * @thread any
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_font_family_list_create(LnvFontCollection *collection, const char *lang,
                                                             LnvFontFamilyList **out_list);

/**
 * The number of families.
 * @return Count; 0 for NULL.
 * @ownership Borrows `list`.
 * @thread any
 * @stability experimental
 */
LNV_API uint32_t lnv_font_family_list_count(const LnvFontFamilyList *list);

/**
 * One family.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, `index` out of range, `size` too small).
 * @ownership The strings live as long as `list`.
 * @thread any
 * @stability experimental
 */
LNV_API LnvResult lnv_font_family_list_get(const LnvFontFamilyList *list, uint32_t index, LnvFontFamilyInfo *out_info);

/**
 * Destroy a list. Accepts NULL.
 * @return None.
 * @ownership Consumes `list`.
 * @thread any
 * @stability experimental
 */
LNV_API void lnv_font_family_list_destroy(LnvFontFamilyList *list);

/* ==== Font queries, styles and metrics ======================================================== */

typedef uint32_t LnvFontStyle;
#define LNV_FONT_STYLE_NORMAL 0u
#define LNV_FONT_STYLE_ITALIC 1u
#define LNV_FONT_STYLE_OBLIQUE 2u

typedef struct LnvFontVariation {
    uint32_t tag;                    /* LNV_FONT_TAG('w','g','h','t') */
    float value;
} LnvFontVariation;

typedef struct LnvFontFeature {
    uint32_t tag;                    /* OpenType feature, e.g. 'liga' */
    uint32_t value;
} LnvFontFeature;

#define LNV_FONT_TAG(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8) | (uint32_t)(uint8_t)(d))

typedef struct LnvFontQuery {
    const char *family;              /* CSS-style list: "Inter, \"Noto Sans\", sans-serif"; NULL = "system-ui" */
    uint16_t weight;                 /* 1..1000; 0 = 400 */
    LnvFontStyle style;
    float stretch;                   /* percent of normal width; 0 = 100 */
    const LnvFontVariation *variations;   /* explicit axes, applied after weight/stretch/style; copied */
    uint32_t variation_count;
} LnvFontQuery;

typedef uint32_t LnvTextDecorationLine;
#define LNV_TEXT_UNDERLINE 0x1u
#define LNV_TEXT_STRIKETHROUGH 0x2u
#define LNV_TEXT_OVERLINE 0x4u

typedef uint32_t LnvTextDecorationStyle;
#define LNV_TEXT_DECORATION_SOLID 0u
#define LNV_TEXT_DECORATION_DOTTED 1u    /* input method composition */
#define LNV_TEXT_DECORATION_THICK 2u     /* input method target clause */
#define LNV_TEXT_DECORATION_WAVY 3u      /* what a spelling checker or a compiler marks */
#define LNV_TEXT_DECORATION_DASHED 4u
#define LNV_TEXT_DECORATION_DOUBLE 5u

typedef struct LnvTextStyle {
    LnvFontQuery font;
    float size;                      /* font size in DIP, > 0 */
    LnvColor8 color;                 /* carried to the glyph runs; layout does not use it: runs that differ only in colour or in
                                      * their decoration are shaped as one. A glyph of several characters has the colour of the first */
    const char *lang;                /* BCP-47 ("zh-Hans", "ja", "ar"); NULL = engine default; copied */
    const LnvFontFeature *features;  /* copied */
    uint32_t feature_count;
    float letter_spacing;            /* DIP after each grapheme cluster; not applied inside cursive joins */
    LnvTextDecorationLine decoration;
    LnvTextDecorationStyle decoration_style;
    LnvColor8 decoration_color;      /* alpha 0 = the text color */
    float decoration_thickness;      /* DIP; 0 = that of the font */
    float decoration_offset;         /* DIP further away from the text: underline down, overline up; ignored for strikethrough */
} LnvTextStyle;

#define LNV_FONT_SYNTHETIC_BOLD 0x1u
#define LNV_FONT_SYNTHETIC_ITALIC 0x2u

typedef struct LnvFontMetrics {      /* scaled to `size` */
    float ascent, descent, line_gap;
    float underline_position, underline_thickness;
    float strikeout_position, strikeout_thickness;
    float x_height, cap_height;
} LnvFontMetrics;

/**
 * Query scaled metrics of `face` at `size` (DIP or pixels). Ascent, descent and line gap come
 * from `hhea`, or `OS/2` typo metrics when the font sets USE_TYPO_METRICS (RFC-0008 §4).
 * @return void (zeroes `out_metrics` for NULL face or non-positive size).
 * @ownership Writes to caller-provided `out_metrics`.
 * @thread any
 * @stability stable
 */
LNV_API void lnv_font_face_metrics(const LnvFontFace *face, float size, LnvFontMetrics *out_metrics);

/**
 * Return the face's context-lifetime unique identifier (unique across all engines of the same
 * LnvContext and never reused while the context lives). Equal ids denote the same font data,
 * face index and variation instance (suitable as a glyph cache key).
 * @return Non-zero face id, or 0 for NULL.
 * @ownership Value return.
 * @thread any
 * @stability stable
 */
LNV_API uint32_t lnv_font_face_id(const LnvFontFace *face);

/**
 * Return the NUL-terminated UTF-8 family name of `face`.
 * @return Borrowed NUL-terminated family name ("" for NULL or unnamed faces).
 * @ownership Borrowed from `face` (valid while its owning collection lives).
 * @thread any
 * @stability stable
 */
LNV_API const char *lnv_font_face_family(const LnvFontFace *face);

/**
 * Whether the letters of `face` are pictures, as in Wingdings: its own name is not readable in it.
 * @return true for a font of symbols; false for NULL.
 * @ownership Borrows `face`.
 * @thread any
 * @stability experimental
 */
LNV_API bool lnv_font_face_is_symbol(const LnvFontFace *face);

/* ==== Paragraph layout and result queries ===================================================== */

typedef struct LnvTextLayout LnvTextLayout;

typedef struct LnvTextStyleRun {
    size_t start, end;               /* byte range in the text; runs are sorted and cover the whole text */
    uint32_t style;                  /* index into LnvTextLayoutDesc::styles */
} LnvTextStyleRun;

typedef uint32_t LnvTextDirection;
#define LNV_TEXT_DIRECTION_AUTO 0u   /* per paragraph: first strong character (UAX #9 P2-P3); LTR if none */
#define LNV_TEXT_DIRECTION_LTR 1u
#define LNV_TEXT_DIRECTION_RTL 2u

typedef uint32_t LnvTextAlign;
#define LNV_TEXT_ALIGN_START 0u      /* left in LTR paragraphs, right in RTL */
#define LNV_TEXT_ALIGN_END 1u
#define LNV_TEXT_ALIGN_LEFT 2u
#define LNV_TEXT_ALIGN_RIGHT 3u
#define LNV_TEXT_ALIGN_CENTER 4u
#define LNV_TEXT_ALIGN_JUSTIFY 5u    /* lines that go on below fill max_width; the others are at the start */

typedef uint32_t LnvTextWrap;
#define LNV_TEXT_WRAP_WORD 0u        /* UAX #14 opportunities; a word wider than the line breaks at grapheme boundaries */
#define LNV_TEXT_WRAP_CHAR 1u        /* any grapheme boundary */
#define LNV_TEXT_WRAP_NONE 2u        /* only hard line breaks */

typedef uint32_t LnvTextLineBreak;
#define LNV_TEXT_LINE_BREAK_NORMAL 0u   /* CSS line-break: normal (ADR-0005 decision 8) */
#define LNV_TEXT_LINE_BREAK_STRICT 1u   /* Japanese small kana etc. may not start a line */

typedef uint32_t LnvTextOverflow;
#define LNV_TEXT_OVERFLOW_CLIP 0u
#define LNV_TEXT_OVERFLOW_ELLIPSIS 1u        /* "…" at the end of the last line kept */
#define LNV_TEXT_OVERFLOW_ELLIPSIS_START 2u  /* "…" at its start: what is kept is the end of the paragraph */
#define LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE 3u /* "…" in its middle, between the start of the line and the end of the paragraph */

#define LNV_TEXT_MAX_LAYOUT_BYTES (16u << 20)
#define LNV_TEXT_MAX_STYLES 65535u

typedef struct LnvTextLayoutDesc {
    uint32_t size;                   /* = sizeof(LnvTextLayoutDesc) */
    LnvFontCollection *fonts;        /* NULL = the engine's system fonts; retained by the layout */
    const char *text;                /* UTF-8; invalid sequences become U+FFFD; copied */
    size_t text_len;                 /* bytes; SIZE_MAX = NUL-terminated */
    const LnvTextStyle *styles;      /* 1..LNV_TEXT_MAX_STYLES; copied */
    uint32_t style_count;
    const LnvTextStyleRun *runs;     /* NULL = styles[0] for all text */
    uint32_t run_count;
    float max_width;                 /* DIP; 0 = unlimited */
    uint32_t max_lines;              /* 0 = unlimited */
    LnvTextDirection direction;
    LnvTextAlign align;
    LnvTextWrap wrap;
    LnvTextLineBreak line_break;
    LnvTextOverflow overflow;
    float line_height;               /* 0 = from the font metrics; > 0 = multiple of styles[0].size */
    uint32_t tab_size;               /* in spaces of styles[0]; 0 = 8 */
} LnvTextLayoutDesc;

LNV_INLINE LnvTextLayoutDesc lnv_text_layout_desc_default(void)
{
    LnvTextLayoutDesc d;
    d.size = (uint32_t)sizeof(LnvTextLayoutDesc);
    d.fonts = NULL;
    d.text = NULL;
    d.text_len = 0u;
    d.styles = NULL;
    d.style_count = 0u;
    d.runs = NULL;
    d.run_count = 0u;
    d.max_width = 0.0f;
    d.max_lines = 0u;
    d.direction = LNV_TEXT_DIRECTION_AUTO;
    d.align = LNV_TEXT_ALIGN_START;
    d.wrap = LNV_TEXT_WRAP_WORD;
    d.line_break = LNV_TEXT_LINE_BREAK_NORMAL;
    d.overflow = LNV_TEXT_OVERFLOW_CLIP;
    d.line_height = 0.0f;
    d.tab_size = 0u;
    return d;
}

typedef struct LnvTextMetrics {
    float width;                     /* widest line advance, DIP */
    float height;                    /* sum of line heights */
    float first_baseline;            /* y of the first line's baseline */
    uint32_t line_count;
    uint32_t missing_glyphs;         /* .notdef glyphs drawn because no font covered the text */
    bool truncated;                  /* max_lines or max_width cut text off */
} LnvTextMetrics;

typedef struct LnvTextLine {
    size_t start, end;               /* byte range (end includes the trailing break, if any) */
    float x;                         /* left edge after alignment, DIP */
    float baseline;                  /* y */
    float ascent, descent, gap;      /* as used for this line */
    float width;                     /* advance width of the line */
    bool rtl;                        /* paragraph direction */
} LnvTextLine;

typedef struct LnvGlyphRun {
    const LnvFontFace *face;
    float size;                      /* DIP */
    uint32_t synthesis;              /* LNV_FONT_SYNTHETIC_BOLD | LNV_FONT_SYNTHETIC_ITALIC */
    uint32_t style;                  /* index into the layout's styles */
    LnvColor8 color;
    uint8_t bidi_level;              /* odd = right to left */
    uint32_t line;
    uint32_t glyph_count;
    const uint32_t *glyphs;          /* glyph ids in visual order */
    const LnvVec2 *positions;        /* baseline origin of each glyph, DIP, relative to the layout origin */
    size_t text_start, text_end;     /* byte range of the run */
} LnvGlyphRun;

typedef struct LnvTextDecorationRect {
    LnvRect rect;                    /* DIP, relative to the layout origin; holds all ink (DOUBLE lines, whole WAVY wave) */
    LnvTextDecorationStyle style;
    LnvColor8 color;
    float thickness;                 /* DIP, of one line */
} LnvTextDecorationRect;

/** One piece of text that moves as a whole. @stability experimental */
typedef struct LnvGlyphPiece {
    uint32_t index;                  /* 0, 1, 2 ... in reading order, over the whole layout */
    uint32_t count;                  /* of all pieces */
    uint32_t line;
    size_t text_start, text_end;     /* bytes; the same for a "…" at the end of a line */
    LnvRect box;                     /* DIP, relative to the layout origin: advance by line height */
} LnvGlyphPiece;

/**
 * Lay out UTF-8 text: paragraphs, bidi (UAX #9), script itemization, font selection and fallback,
 * OpenType shaping (HarfBuzz hb-ot), line breaking (UAX #14 + platform SA breaks), truncation and
 * in-line bidi reordering (L1-L2). The resulting layout is immutable.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (runs out of order or not covering the text, bad style
 *         index, size <= 0, NaN), LNV_ERR_LIMIT_EXCEEDED (LNV_TEXT_MAX_LAYOUT_BYTES),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_layout`; destroy with lnv_text_layout_destroy (any thread), before
 *            destroying `engine`.
 * @thread any (concurrent calls on one engine are allowed)
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_text_layout_create(LnvTextEngine *engine, const LnvTextLayoutDesc *desc,
                                                        LnvTextLayout **out_layout);

/**
 * Destroy an immutable text layout and release its font collection reference. Accepts NULL.
 * @return void.
 * @ownership Releases `layout` owned by the caller.
 * @thread any
 * @stability stable
 */
LNV_API void lnv_text_layout_destroy(LnvTextLayout *layout);

/**
 * Return the text engine that created `layout` (borrowed; valid until the engine is destroyed).
 * @return Borrowed engine pointer, or NULL for NULL layout.
 * @ownership Borrowed from `layout`.
 * @thread any
 * @stability stable
 */
LNV_API LnvTextEngine *lnv_text_layout_engine(const LnvTextLayout *layout);

/**
 * Query overall layout metrics (widest line, total height, first baseline, line count, missing
 * glyph count and truncation flag).
 * @return void (zeroes `out_metrics` for NULL layout).
 * @ownership Writes to caller-provided `out_metrics`.
 * @thread any
 * @stability stable
 */
LNV_API void lnv_text_layout_metrics(const LnvTextLayout *layout, LnvTextMetrics *out_metrics);

/**
 * Query metrics and byte range for line `index`.
 * @return true if `index` is in range and `out_line` was written; false otherwise.
 * @ownership Writes to caller-provided `out_line`.
 * @thread any
 * @stability stable
 */
LNV_API bool lnv_text_layout_line(const LnvTextLayout *layout, uint32_t index, LnvTextLine *out_line);

/**
 * Return the total number of positioned glyph runs across all lines of `layout`.
 * @return Number of glyph runs, or 0 for NULL.
 * @ownership Value return.
 * @thread any
 * @stability stable
 */
LNV_API uint32_t lnv_text_layout_run_count(const LnvTextLayout *layout);

/**
 * Query positioned glyph run `index`. Pointers in `*out_run` (`face`, `glyphs`, `positions`) stay
 * valid while `layout` lives.
 * @return true if `index` is in range and `out_run` was written; false otherwise.
 * @ownership Writes to caller-provided `out_run`; internal arrays remain owned by `layout`.
 * @thread any
 * @stability stable
 */
LNV_API bool lnv_text_layout_run(const LnvTextLayout *layout, uint32_t index, LnvGlyphRun *out_run);

/**
 * Return the number of merged decoration rectangles (underlines and strikethroughs) in `layout`.
 * @return Number of decoration rectangles, or 0 for NULL.
 * @ownership Value return.
 * @thread any
 * @stability stable
 */
LNV_API uint32_t lnv_text_layout_decoration_count(const LnvTextLayout *layout);

/**
 * Query decoration rectangle `index`.
 * @return true if `index` is in range and `out_rect` was written; false otherwise.
 * @ownership Writes to caller-provided `out_rect`.
 * @thread any
 * @stability stable
 */
LNV_API bool lnv_text_layout_decoration(const LnvTextLayout *layout, uint32_t index,
                                        LnvTextDecorationRect *out_rect);

/**
 * How many pieces `layout` has that can move by themselves: letters with their marks, ligatures, whole words of scripts whose letters
 * join or change each other (Arabic, Mongolian, Devanagari ...). Spaces are not counted.
 * @return Number of pieces, or 0 for NULL.
 * @ownership Value return.
 * @thread any
 * @stability experimental
 */
LNV_API uint32_t lnv_text_layout_piece_count(const LnvTextLayout *layout);

/**
 * Piece `index` in reading order. It is counted anew from the beginning each time: to go through all pieces of a long text, use the
 * callback of lnv_canvas_draw_text_layout_ex.
 * @return true if there is such a piece and `out_piece` was written.
 * @ownership Writes to caller-provided `out_piece`.
 * @thread any
 * @stability experimental
 */
LNV_API bool lnv_text_layout_piece(const LnvTextLayout *layout, uint32_t index, LnvGlyphPiece *out_piece);

/* ==== Hit testing, carets, selection and navigation (RFC-0008 §6) ============================= */

typedef uint32_t LnvTextAffinity;
#define LNV_TEXT_AFFINITY_DOWNSTREAM 0u   /* the caret belongs to the character after the offset */
#define LNV_TEXT_AFFINITY_UPSTREAM 1u     /* ... to the character before it (end of a wrapped line, bidi edges) */

typedef struct LnvTextPosition {
    size_t offset;
    LnvTextAffinity affinity;
} LnvTextPosition;

typedef struct LnvTextCaret {
    LnvRect primary;                 /* DIP, width 0: callers widen it */
    LnvRect secondary;               /* at a bidi boundary: where the other direction's text continues */
    bool has_secondary;
    uint32_t line;
} LnvTextCaret;

typedef uint32_t LnvTextMovement;
#define LNV_TEXT_MOVE_LEFT 0u            /* one grapheme cluster, visually */
#define LNV_TEXT_MOVE_RIGHT 1u
#define LNV_TEXT_MOVE_WORD_LEFT 2u       /* to the previous word start, visually */
#define LNV_TEXT_MOVE_WORD_RIGHT 3u
#define LNV_TEXT_MOVE_LINE_START 4u      /* visual start of the line */
#define LNV_TEXT_MOVE_LINE_END 5u
#define LNV_TEXT_MOVE_NEXT 6u            /* one grapheme cluster, logically (delete forward) */
#define LNV_TEXT_MOVE_PREV 7u            /* (backspace) */

/**
 * Find the closest UTF-8 byte position and affinity to `point` (DIP, relative to the layout
 * origin).
 * @return true if `point` lies inside a line's bounding box; false if clamped to the nearest edge.
 * @ownership Writes to caller-provided `out_position`.
 * @thread any
 * @stability stable
 */
LNV_API bool lnv_text_layout_hit_test(const LnvTextLayout *layout, LnvVec2 point, LnvTextPosition *out_position);

/**
 * Compute caret geometry (width 0 DIP) for `position`. At a bidi direction boundary, both primary
 * and secondary carets are returned (`has_secondary = true`), ordered by `position.affinity`.
 * Offsets not on a grapheme cluster boundary are snapped to the nearest boundary (warning once in
 * Debug builds).
 * @return void (zeroes `out_caret` for NULL layout).
 * @ownership Writes to caller-provided `out_caret`.
 * @thread any
 * @stability stable
 */
LNV_API void lnv_text_layout_caret(const LnvTextLayout *layout, LnvTextPosition position, LnvTextCaret *out_caret);

/**
 * Compute visual selection rectangles covering logical UTF-8 byte range `[start, end)`. Bidirectional
 * selections may produce multiple disjoint rectangles on a single line. Writes up to `capacity`
 * rectangles into `rects` (may be NULL when `capacity == 0`) and returns the total rectangle count.
 * @return Total number of selection rectangles covering `[start, end)`.
 * @ownership Writes to caller-provided `rects` buffer.
 * @thread any
 * @stability stable
 */
LNV_API uint32_t lnv_text_layout_selection_rects(const LnvTextLayout *layout, size_t start, size_t end,
                                                 LnvRect *rects, uint32_t capacity);

/**
 * Move a text position visually (LEFT/RIGHT/WORD_LEFT/WORD_RIGHT/LINE_START/LINE_END) or logically
 * (NEXT/PREV grapheme cluster) within `layout`.
 * @return New UTF-8 byte position and affinity.
 * @ownership Value return.
 * @thread any
 * @stability stable
 */
LNV_API LnvTextPosition lnv_text_layout_move(const LnvTextLayout *layout, LnvTextPosition from,
                                             LnvTextMovement movement);

/* ==== Rasterization and glyph outlines (owner thread, RFC-0008 §7) ============================ */

typedef uint32_t LnvGlyphRasterMode;
#define LNV_GLYPH_RASTER_GRAY 0u     /* 8-bit coverage (A8) */
#define LNV_GLYPH_RASTER_COLOR 1u    /* the glyph's color data (COLRv1, else COLRv0, else CBDT/sbix) as
                                        premultiplied sRGB RGBA8; a glyph without color data comes out as
                                        with GRAY (format A8) */

typedef uint32_t LnvGlyphHinting;
#define LNV_GLYPH_HINTING_NONE 0u
#define LNV_GLYPH_HINTING_LIGHT 1u   /* vertical-only (FT_LOAD_TARGET_LIGHT); advances unchanged */

#define LNV_TEXT_MAX_RASTER_PX 512.0f

/* Limits for COLOR (fonts are untrusted input; ADR-0005 decision 15). Going over one fails the
 * glyph with LNV_ERR_LIMIT_EXCEEDED; nothing is half drawn. */
#define LNV_TEXT_MAX_COLOR_DEPTH 32u                  /* nested paints along one path of the paint graph */
#define LNV_TEXT_MAX_COLOR_PAINTS 65536u              /* paint records visited for one glyph */
#define LNV_TEXT_MAX_COLOR_STOPS 1024u                /* stops in one color line */
#define LNV_TEXT_MAX_COLOR_SCRATCH_BYTES (64u << 20)  /* compositor buffers for one glyph */
#define LNV_TEXT_MAX_BITMAP_STRIKE_PX 2048u           /* CBDT/sbix PNG width and height before scaling */

typedef struct LnvGlyphRasterDesc {
    uint32_t size;                   /* = sizeof(LnvGlyphRasterDesc) (RFC-0021 §3.2) */
    float size_px;                   /* physical pixels; > 0 and <= 512 */
    uint32_t subpixel_x;             /* 0..3: x offset in quarter pixels (Text §4, Render2D cache key) */
    uint32_t synthesis;              /* LNV_FONT_SYNTHETIC_* from the glyph run */
    LnvGlyphRasterMode mode;
    LnvGlyphHinting hinting;         /* part of the Render2D cache key */
    /* Added for COLOR (T2-TEXT-02); ignored by GRAY. Zero-initialize for defaults. */
    LnvColor8 foreground;            /* COLR "current color": palette index 0xFFFF and foreground paints; straight alpha */
    uint32_t palette;                /* CPAL palette index; out of range means 0 */
} LnvGlyphRasterDesc;

/** Frozen 1.0 minimum byte size of LnvGlyphRasterDesc (RFC-0021 §3.3). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GLYPH_RASTER_DESC_SIZE_1_0)
#  define LNV_GLYPH_RASTER_DESC_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGlyphRasterDesc, palette))
#endif

LNV_INLINE LnvGlyphRasterDesc lnv_glyph_raster_desc_default(void)
{
    LnvGlyphRasterDesc d;
    d.size = (uint32_t)sizeof(LnvGlyphRasterDesc);
    d.size_px = 0.0f;
    d.subpixel_x = 0u;
    d.synthesis = 0u;
    d.mode = LNV_GLYPH_RASTER_GRAY;
    d.hinting = LNV_GLYPH_HINTING_NONE;
    d.foreground.r = 0u;
    d.foreground.g = 0u;
    d.foreground.b = 0u;
    d.foreground.a = 0u;
    d.palette = 0u;
    return d;
}

typedef uint32_t LnvGlyphBitmapFormat;
#define LNV_GLYPH_BITMAP_A8 0u
#define LNV_GLYPH_BITMAP_RGBA8_PREMUL 1u        /* bytes R, G, B, A; sRGB encoded, premultiplied alpha */

#define LNV_GLYPH_BITMAP_USES_FOREGROUND 0x1u   /* the pixels depend on desc->foreground (cache key) */

typedef struct LnvGlyphBitmap {
    uint32_t width, height;          /* 0, 0 for blank glyphs (space) */
    int32_t left, top;               /* bitmap origin relative to the pen position, pixels, y up */
    uint32_t pitch;                  /* bytes per row */
    const uint8_t *pixels;           /* valid until the next rasterize call on this engine */
    LnvGlyphBitmapFormat format;     /* always LNV_GLYPH_BITMAP_A8 for GRAY */
    uint32_t flags;                  /* LNV_GLYPH_BITMAP_* */
} LnvGlyphBitmap;

/**
 * Return true if `face` has color glyph data this build can draw: COLR (v0 or v1) with CPAL, or
 * CBDT/CBLC or sbix when Lunivect::Image is enabled. Computed when the face is created.
 * @return true if the face can produce color glyphs, false otherwise (or for NULL).
 * @ownership Value return.
 * @thread any
 * @stability stable
 */
LNV_API bool lnv_font_face_has_color(const LnvFontFace *face);

/**
 * Rasterize one glyph into an 8-bit grayscale coverage bitmap (GRAY) or premultiplied sRGB RGBA8
 * bitmap (COLOR: COLRv1, else COLRv0, else CBDT/sbix, else fallback to GRAY). Hinting never
 * changes horizontal advances, so layouts stay valid at every scale. `face` must belong to a
 * collection of `engine` (otherwise LNV_ERR_INVALID_ARGUMENT). Returned pixel pointer stays valid
 * until the next rasterize call or engine destruction.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_LIMIT_EXCEEDED (size_px above 512, or a COLOR limit),
 *         LNV_ERR_INVALID_DATA (malformed glyph or paint graph, paint cycle, PNG that does not decode),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Writes metadata to `out_bitmap`; pixel storage is owned by `engine`.
 * @thread owner thread of `engine`
 * @stability stable
 */
LNV_API LnvResult lnv_text_rasterize_glyph(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph,
                                           const LnvGlyphRasterDesc *desc, LnvGlyphBitmap *out_bitmap);

/**
 * Extract the vector outline of `glyph` at `size` (DIP or pixels, caller's choice), y down,
 * origin at the pen position, as `LnvPathData` (lunivect/core/path.h). `face` must belong to a
 * collection of `engine` (otherwise LNV_ERR_INVALID_ARGUMENT). Returned arrays stay valid until
 * the next outline call or engine destruction.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_NOT_FOUND (bitmap-only glyph), LNV_ERR_INVALID_DATA, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Writes path views to `out_path`; verb and point storage is owned by `engine`.
 * @thread owner thread of `engine`
 * @stability stable
 */
LNV_API LnvResult lnv_text_glyph_outline(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, float size,
                                         uint32_t synthesis, LnvPathData *out_path);

/* ==== Plain-text boundaries (UAX #29) ========================================================= */

/**
 * Return the byte offset of the next grapheme cluster boundary after `offset` in UTF-8 `text`.
 * Offsets inside a cluster or multi-byte sequence snap cleanly to the next boundary.
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` for the call.
 * @thread any
 * @stability stable
 */
LNV_API size_t lnv_text_next_grapheme(const char *text, size_t len, size_t offset);

/**
 * Return the byte offset of the previous grapheme cluster boundary before `offset` in UTF-8 `text`.
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` for the call.
 * @thread any
 * @stability stable
 */
LNV_API size_t lnv_text_prev_grapheme(const char *text, size_t len, size_t offset);

/**
 * Return the byte offset of the next word boundary after `offset` in UTF-8 `text` (UAX #29).
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` and `lang` for the call.
 * @thread any
 * @stability stable
 */
LNV_API size_t lnv_text_next_word(const char *text, size_t len, size_t offset, const char *lang);

/**
 * Return the byte offset of the previous word boundary before `offset` in UTF-8 `text` (UAX #29).
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` and `lang` for the call.
 * @thread any
 * @stability stable
 */
LNV_API size_t lnv_text_prev_word(const char *text, size_t len, size_t offset, const char *lang);

/**
 * The columns that `text` takes in a terminal, or in anything else that has a cell for each character: 2 for a wide character
 * (East Asian Width W and F) and for an emoji, also if it is made of several, a flag, or a narrow character with U+FE0F; 0 for
 * control characters and what is not seen, and for marks over and under the character before; else 1. A vowel sign beside its
 * letter takes a column, but for some that Unicode counts to the letter, such as U+09BE and U+0BBE: 0. It depends on Unicode only,
 * not on a font.
 * @param len  bytes, or SIZE_MAX: `text` ends with a NUL.
 * @return Number of columns; 0 if `text` is NULL.
 * @ownership Borrows `text`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_text_cell_width(const char *text, size_t len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_TEXT_H */
