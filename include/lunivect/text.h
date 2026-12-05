/*
 * Lunivect Text - font management, shaping, layout, navigation and rasterization (RFC-0008).
 * SPDX-License-Identifier: MIT
 *
 * Depends on Lunivect::Core only. Every byte offset is a UTF-8 byte offset.
 */
#ifndef LUNIVECT_TEXT_H
#define LUNIVECT_TEXT_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

/* ==== Engine and font collections ============================================================= */

typedef struct LnvTextEngine LnvTextEngine;
typedef struct LnvFontCollection LnvFontCollection;
typedef struct LnvFontFace LnvFontFace;

typedef struct LnvTextEngineDesc {
    uint32_t size;                   /* = sizeof(LnvTextEngineDesc) */
    const char *default_lang;        /* BCP-47; NULL = the system UI language */
    uint32_t shaping_cache_bytes;    /* 0 = 4 MiB (Text §8) */
    uint32_t fallback_cache_entries; /* 0 = 4096 (ADR-0005 decision 11) */
    uint32_t flags;                  /* LNV_TEXT_ENGINE_* */
} LnvTextEngineDesc;

#define LNV_TEXT_ENGINE_REPORT_MISSING 0x1u   /* log every code point no font covers (debugging) */

/**
 * Create a text engine: FreeType, the caches, and the default font collection (system fonts).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns the engine; destroy after every layout and collection made from it.
 * @thread owner thread of `ctx`
 * @stability experimental
 */
LNV_API LnvResult lnv_text_engine_create(LnvContext *ctx, const LnvTextEngineDesc *desc, LnvTextEngine **out_engine);

/**
 * Destroy a text engine. Accepts NULL.
 * @return void.
 * @ownership Releases the engine owned by the caller.
 * @thread owner thread of the engine
 * @stability experimental
 */
LNV_API void lnv_text_engine_destroy(LnvTextEngine *engine);

/**
 * Return the engine's immutable collection of system fonts (borrowed; retain to keep it past
 * the engine call).
 * @return Borrowed pointer to the system font collection, or NULL for NULL engine.
 * @ownership Borrowed from `engine`; call lnv_font_collection_retain to take a reference.
 * @thread any
 * @stability experimental
 */
LNV_API LnvFontCollection *lnv_text_engine_system_fonts(LnvTextEngine *engine);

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

#define LNV_FONT_COLLECTION_NO_SYSTEM 0x1u   /* only `sources`: no system fonts, no system fallback */

#define LNV_TEXT_MAX_FONT_BYTES (256u << 20)   /* per font file or blob; untrusted input */

/**
 * Create an immutable font collection. Application sources in `desc->sources` are validated
 * immediately (rejecting corrupt or oversized fonts); system fonts are parsed lazily on first use.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO, LNV_ERR_INVALID_DATA (not a font, or a table
 *         FreeType or HarfBuzz rejects), LNV_ERR_LIMIT_EXCEEDED (above LNV_TEXT_MAX_FONT_BYTES),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Starts with one reference; release with lnv_font_collection_release.
 * @thread owner thread of the engine
 * @stability experimental
 */
LNV_API LnvResult lnv_font_collection_create(LnvTextEngine *engine, const LnvFontCollectionDesc *desc,
                                             LnvFontCollection **out_collection);

/**
 * Increment the reference count of `collection`. Accepts NULL.
 * @return void.
 * @ownership Caller acquires an additional reference to release later.
 * @thread any
 * @stability experimental
 */
LNV_API void lnv_font_collection_retain(LnvFontCollection *collection);

/**
 * Decrement the reference count of `collection` and free it when the last reference is released.
 * Accepts NULL.
 * @return void.
 * @ownership Releases one caller reference.
 * @thread any
 * @stability experimental
 */
LNV_API void lnv_font_collection_release(LnvFontCollection *collection);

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
 * @stability experimental
 */
LNV_API void lnv_font_face_metrics(const LnvFontFace *face, float size, LnvFontMetrics *out_metrics);

/**
 * Return the face's engine-lifetime unique identifier. Equal ids denote the same font data,
 * face index and variation instance (suitable as a glyph cache key).
 * @return Non-zero face id, or 0 for NULL.
 * @ownership Value return.
 * @thread any
 * @stability experimental
 */
LNV_API uint32_t lnv_font_face_id(const LnvFontFace *face);

/**
 * Return the NUL-terminated UTF-8 family name of `face`.
 * @return Borrowed NUL-terminated family name ("" for NULL or unnamed faces).
 * @ownership Borrowed from `face` (valid while its owning collection lives).
 * @thread any
 * @stability experimental
 */
LNV_API const char *lnv_font_face_family(const LnvFontFace *face);

/* ==== Plain-text boundaries (UAX #29) ========================================================= */

/**
 * Return the byte offset of the next grapheme cluster boundary after `offset` in UTF-8 `text`.
 * Offsets inside a cluster or multi-byte sequence snap cleanly to the next boundary.
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` for the call.
 * @thread any
 * @stability experimental
 */
LNV_API size_t lnv_text_next_grapheme(const char *text, size_t len, size_t offset);

/**
 * Return the byte offset of the previous grapheme cluster boundary before `offset` in UTF-8 `text`.
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` for the call.
 * @thread any
 * @stability experimental
 */
LNV_API size_t lnv_text_prev_grapheme(const char *text, size_t len, size_t offset);

/**
 * Return the byte offset of the next word boundary after `offset` in UTF-8 `text` (UAX #29).
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` and `lang` for the call.
 * @thread any
 * @stability experimental
 */
LNV_API size_t lnv_text_next_word(const char *text, size_t len, size_t offset, const char *lang);

/**
 * Return the byte offset of the previous word boundary before `offset` in UTF-8 `text` (UAX #29).
 * @return Byte offset in [0, len].
 * @ownership Borrows `text` and `lang` for the call.
 * @thread any
 * @stability experimental
 */
LNV_API size_t lnv_text_prev_word(const char *text, size_t len, size_t offset, const char *lang);

LNV_EXTERN_C_END

#endif /* LUNIVECT_TEXT_H */
