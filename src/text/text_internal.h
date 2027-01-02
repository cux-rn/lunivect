/*
 * Lunivect Text - internal types, caches, font matching and platform SPI (T2-TEXT-01).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TEXT_INTERNAL_H
#define LUNIVECT_TEXT_INTERNAL_H

#include "lunivect/text.h"

#include <hb.h>
#include <hb-ot.h>

#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
#  define LNV_TEXT_ALIGNOF(T) alignof(T)
#else
#  define LNV_TEXT_ALIGNOF(T) _Alignof(T)
#endif

LNV_EXTERN_C_BEGIN

#define LNV_TEXT_DEFAULT_SHAPING_CACHE_BYTES (4u << 20)
#define LNV_TEXT_DEFAULT_FALLBACK_CACHE_ENTRIES 4096u
/* Upper bound for LnvTextEngineDesc.fallback_cache_entries (larger values: LNV_ERR_INVALID_ARGUMENT).
 * Keeps the open-addressing index (2x nodes, power of two) well inside uint32_t. */
#define LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES (1u << 20)
#define LNV_TEXT_FACE_BLOCK_CAP 32u
#define LNV_TEXT_SCRATCH_POOL_CAP 16u
#define LNV_TEXT_SHAPE_CACHE_MAX_INPUT_BYTES 256u
#define LNV_TEXT_FT_CACHE_CAP 32u
#define LNV_TEXT_FAMILY_NAME_CAP 128u          /* of a family name with its NUL; longer ones are not used */
#define LNV_TEXT_MAX_FAMILIES 65536u           /* in a list (RFC-0041 §10.8) */

/* A function with several callers that would only make the program larger if it were inlined. */
#if defined(_MSC_VER)
#  define LNV_TEXT_ONCE_ __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#  define LNV_TEXT_ONCE_ __attribute__((noinline))
#else
#  define LNV_TEXT_ONCE_
#endif

/* Internal COLRv1/COLRv0 pixel workload budget (KI-068): caps per-glyph shading/compositing
 * work to max(2^24, 256 * canvas_area) without altering frozen public constants in text.h. */
#define LNV_TEXT_COLOR_PIXEL_BUDGET_MIN (16777216ull) /* 2^24 */
#define LNV_TEXT_COLOR_PIXEL_BUDGET_MULT (256ull)
#define LNV_TEXT_COLOR_PAINT_WORK_BASE (256ull)
#define LNV_TEXT_COLOR_OUTLINE_WORK_BASE (4096ull)

typedef struct LnvTextPlat_ LnvTextPlat_;

/* Refcounted immutable font byte blob (shared by faces in a TTC or across collections). */
typedef struct LnvTextBlob_ {
    const LnvAllocator *alloc;
    const uint8_t *data;
    size_t size;
    size_t alloc_size;
    size_t alloc_align;
    bool owned;
    bool mapped;                 /* `data` is the file itself: lnv_text_blob_map_file_ */
    uint64_t content_hash;
    LnvAtomicU32 refs;
    hb_blob_t *hb_blob;
} LnvTextBlob_;

/* A file of the system that the platform part has read, by a hash of its path or key. It holds one reference; once
 * nobody else holds one, lnv_text_drop_unused_files_ lets it go (KI-2113). */
typedef struct LnvTextCachedFile_ {
    uint64_t path_hash;
    LnvTextBlob_ *blob;
} LnvTextCachedFile_;

struct LnvFontFace {
    uint32_t id;
    LnvTextEngine *owner_engine; /* engine whose collections own this face (RFC-0008 §7) */
    LnvTextBlob_ *blob;
    uint32_t face_index;
    char family[128];
    uint16_t weight;             /* 1..1000 */
    LnvFontStyle style;
    float stretch;               /* percent, e.g. 100.0 */
    bool is_variable;
    bool fixed_opsz;             /* true when OS family name differs from SFNT name ID 16/1 (KI-2121) */
    bool has_colr;               /* COLR (v0 or v1) + CPAL */
    bool has_bitmap_color;       /* CBDT/CBLC or sbix PNG strikes */
    bool has_color;              /* has_colr || (has_bitmap_color && LNV_HAS_IMAGE) */
    bool system_draws;           /* its outlines are in a format of the system: lnv_text_plat_glyph_path_ (Apple only) */
    uint16_t upem;
    LnvFontMetrics unit_metrics; /* metrics at size = 1.0 */
    hb_face_t *hb_face;          /* immutable */
    hb_font_t *hb_font;          /* immutable, hb-ot funcs, variations applied */
    LnvFontVariation *variations;
    uint32_t variation_count;
    uint64_t variation_hash;
};

/* Grow-only slab of dynamically loaded system / variable-instance faces inside a collection,
 * so previously handed-out `const LnvFontFace *` pointers never move. */
typedef struct LnvTextFaceBlock_ {
    struct LnvTextFaceBlock_ *next;
    uint32_t count;
    LnvFontFace *faces[LNV_TEXT_FACE_BLOCK_CAP];
} LnvTextFaceBlock_;

struct LnvFontCollection {
    LnvTextEngine *engine;
    uint64_t collection_id;
    LnvAtomicU32 refs;
    bool no_system;
    LnvFontFace **app_faces;
    uint32_t app_face_count;
    LnvFontCollection *system_ref; /* retained ref to engine->system_fonts, which keeps the system fonts that this one
                                      loads; NULL: no_system, or it keeps them itself (OWN_SYSTEM_FONTS) */
    LnvMutex dynamic_lock;
    LnvTextFaceBlock_ *dynamic_head;
};

typedef struct LnvTextFaceIdEntry_ {
    uint64_t blob_hash;
    uint32_t face_index;
    uint64_t var_hash;
    uint32_t face_id;
} LnvTextFaceIdEntry_;

#define LNV_TEXT_PRES_DEFAULT 0u
#define LNV_TEXT_PRES_EMOJI 1u
#define LNV_TEXT_PRES_TEXT 2u

typedef struct LnvTextFallbackKey_ {
    uint64_t collection_id;
    uint64_t cluster_hash;
    uint64_t query_hash;
    uint32_t presentation; /* LNV_TEXT_PRES_* (RFC-0008 §4 Emoji presentation) */
} LnvTextFallbackKey_;

typedef struct LnvTextFallbackNode_ {
    LnvTextFallbackKey_ key;
    const LnvFontFace *face; /* NULL = cached miss (.notdef) */
    uint32_t synthesis;
    bool occupied;
    uint32_t prev;           /* LRU doubly-linked list indices (UINT32_MAX = none) */
    uint32_t next;
} LnvTextFallbackNode_;

struct LnvTextEngine {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    uint64_t owner_thread;
    char default_lang[64];
    uint32_t shaping_cache_bytes;
    uint32_t fallback_cache_entries;
    uint32_t flags;

    void *ft_lib; /* FT_Library; touched ONLY on owner_thread */

    LnvMutex lock;
    uint64_t next_collection_id;
    LnvTextFaceIdEntry_ *face_ids;
    uint32_t face_id_count;
    uint32_t face_id_cap;

    /* Fallback LRU cache (ADR-0005 decision 11) */
    LnvTextFallbackNode_ *fb_nodes;
    uint32_t *fb_buckets;    /* power-of-two open-addressing index -> node index or UINT32_MAX */
    uint32_t fb_bucket_cap;
    uint32_t fb_node_cap;
    uint32_t fb_node_used;
    uint32_t fb_lru_head;    /* most recently used */
    uint32_t fb_lru_tail;    /* least recently used */
    uint32_t fb_free_head;   /* purged nodes below fb_node_used, linked through `next` */

    /* Deferred FT_Face cleanup queue (populated on any thread, drained on owner_thread) */
    void **retired_ft_faces;
    uint32_t retired_ft_count;
    uint32_t retired_ft_cap;

    /* Owner-thread-only FreeType face cache & reusable raster/outline output buffers (RFC-0008 §7). */
    struct LnvTextFtCacheEntry_ {
        uint32_t face_id;
        LnvTextBlob_ *blob;           /* retained while cached ONLY when blob_owned == true */
        const LnvTextBlob_ *blob_ptr; /* identity match only; never dereferenced when !blob_owned */
        void *ft_face;                /* FT_Face */
        uint64_t last_use;
        bool blob_owned;
    } ft_cache[LNV_TEXT_FT_CACHE_CAP];
    uint64_t ft_cache_tick;
    LnvAtomicU32 ft_cache_gen;        /* bumped on collection teardown to invalidate borrowed faces */
    uint32_t ft_cache_seen_gen;

    uint8_t *raster_buf;
    size_t raster_buf_cap;

    /* Reusable COLRv1 compositor scratch arena (owner thread only, capped at LNV_TEXT_MAX_COLOR_SCRATCH_BYTES). */
    uint8_t *color_scratch;
    size_t color_scratch_cap;
    /* Last COLRv1/COLRv0 rasterization workload telemetry (owner thread only, for unit tests). */
    uint64_t last_color_pixel_work;
    uint64_t last_color_pixel_budget;
    uint32_t last_color_paints_visited;

    LnvPathVerb *outline_verbs;
    uint32_t outline_verb_cap;
    LnvVec2 *outline_points;
    uint32_t outline_point_cap;

    /* Per-thread reusable HarfBuzz + SheenBidi scratch pool (lock-protected pop/push,
     * freed cleanly in lnv_text_engine_destroy so LeakSanitizer never sees TLS leaks). */
    LnvMutex scratch_lock;
    hb_buffer_t *scratch_hb[LNV_TEXT_SCRATCH_POOL_CAP];
    void *scratch_script[LNV_TEXT_SCRATCH_POOL_CAP];
    uint32_t scratch_count;

    /* Shared LRU shaping cache (Text §8, default 4 MiB, stores upem-unit HarfBuzz outputs). */
    LnvMutex shape_lock;
    struct LnvTextShapeEntry_ *shape_head; /* MRU */
    struct LnvTextShapeEntry_ *shape_tail; /* LRU */
    struct LnvTextShapeEntry_ **shape_buckets;
    uint32_t shape_bucket_cap;
    size_t shape_bytes_used;
    size_t shape_bytes_limit;

    LnvTextPlat_ *plat;
    LnvFontCollection *system_fonts;
};

/* Cached glyph output in font design units (upem), independent of font size. */
typedef struct LnvTextShapedGlyph_ {
    uint32_t glyph_id;
    int32_t x_advance;
    int32_t y_advance;
    int32_t x_offset;
    int32_t y_offset;
    uint32_t cluster_delta; /* byte offset relative to shaped run start */
} LnvTextShapedGlyph_;

/* Packed in one heap allocation: header, then glyph_count LnvTextShapedGlyph_
 * elements, then text_len UTF-8 bytes (KI-1328). Keeps a full 4 MiB cache at
 * one-third the live heap blocks and cuts LRU block-count churn accordingly. */
typedef struct LnvTextShapeEntry_ {
    uint64_t hash;
    uint32_t face_id;
    uint32_t hb_script;
    uint32_t hb_dir;
    uint64_t lang_hash;
    uint64_t feat_hash;
    uint32_t pre_len;
    uint32_t slice_len;
    uint32_t text_len;
    uint32_t glyph_count;
    size_t mem_bytes;
    struct LnvTextShapeEntry_ *bucket_next;
    struct LnvTextShapeEntry_ *lru_prev;
    struct LnvTextShapeEntry_ *lru_next;
} LnvTextShapeEntry_;

LNV_STATIC_ASSERT(LNV_TEXT_ALIGNOF(LnvTextShapeEntry_) >= LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_),
                  "LnvTextShapeEntry_ alignment must satisfy trailing LnvTextShapedGlyph_ array");

LNV_INLINE LnvTextShapedGlyph_ *lnv_text_shape_entry_glyphs_(LnvTextShapeEntry_ *en)
{
    return (LnvTextShapedGlyph_ *)(void *)(en + 1);
}

LNV_INLINE const LnvTextShapedGlyph_ *lnv_text_shape_entry_glyphs_const_(const LnvTextShapeEntry_ *en)
{
    return (const LnvTextShapedGlyph_ *)(const void *)(en + 1);
}

LNV_INLINE uint8_t *lnv_text_shape_entry_text_(LnvTextShapeEntry_ *en)
{
    return (uint8_t *)(void *)(en + 1) + (size_t)en->glyph_count * sizeof(LnvTextShapedGlyph_);
}

LNV_INLINE const uint8_t *lnv_text_shape_entry_text_const_(const LnvTextShapeEntry_ *en)
{
    return (const uint8_t *)(const void *)(en + 1) + (size_t)en->glyph_count * sizeof(LnvTextShapedGlyph_);
}

/* Internal positioned run (extends LnvGlyphRun with byte clusters & horizontal extents for PR 3). */
typedef struct LnvTextRunInternal_ {
    LnvGlyphRun pub;
    uint32_t glyph_offset; /* offset into layout->glyphs / positions / glyph_clusters */
    float x_min;           /* visual left edge in DIP */
    float x_max;           /* visual right edge in DIP */
    bool is_ellipsis;
} LnvTextRunInternal_;

struct LnvTextLayout {
    const LnvAllocator *alloc;
    LnvFontCollection *fonts; /* retained */
    char *text;               /* copied original UTF-8 bytes (NUL-terminated) */
    size_t text_len;
    LnvTextMetrics metrics;
    float max_width;
    LnvTextAlign align;

    LnvTextLine *lines;
    uint32_t line_count;

    LnvTextRunInternal_ *runs;
    uint32_t run_count;

    uint32_t *glyphs;         /* flat pool of glyph ids */
    LnvVec2 *positions;       /* flat pool of baseline origins (DIP) */
    size_t *glyph_clusters;   /* flat pool of UTF-8 byte offsets per glyph (for PR 3 hit-test/caret) */
    float *glyph_advances;    /* flat pool of glyph x advances in DIP (for PR 3 caret/ligatures) */
    uint32_t total_glyphs;

    LnvTextDecorationRect *decorations;
    uint32_t *dec_lines;
    uint32_t decoration_count;
};

/* Bit 31 of LnvTextLayout::dec_lines[i] marks decorations that carry an explicit decoration_color. */
#define LNV_TEXT_DEC_EXPLICIT_COLOR_ 0x80000000u

/* Owning line index of decoration `index` (used by Render2D for line-left phase alignment). */
uint32_t lnv_text_layout_decoration_line_(const LnvTextLayout *layout, uint32_t index);

/* ---- Common allocator & error helpers -------------------------------------------------------- */
void *lnv_text_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align);
LnvResult lnv_text_fail_(LnvTextEngine *e, LnvResult err, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
void lnv_text_init_unibreak_once_(void);

/* ---- Blob & face helpers (text_engine.c) ----------------------------------------------------- */
LnvResult lnv_text_blob_create_owned_(const LnvAllocator *alloc, uint8_t *data, size_t size, LnvTextBlob_ **out_blob);
LnvResult lnv_text_blob_create_borrowed_(const LnvAllocator *alloc, const void *data, size_t size,
                                         LnvTextBlob_ **out_blob);
LnvResult lnv_text_blob_from_file_(const LnvAllocator *alloc, const char *path, LnvTextBlob_ **out_blob);
#if defined(_WIN32)
/* Map a read-only system font file (e.g. %WINDIR%\Fonts) without keeping the file handle open (KI-2113). */
LnvResult lnv_text_blob_map_file_w_(const LnvAllocator *alloc, const wchar_t *wpath, LnvTextBlob_ **out_blob);
#else
/* Map a non-user-writable regular font file; falls back to lnv_text_blob_from_file_ if writable or mmap fails (KI-2113). */
LnvResult lnv_text_blob_map_or_read_file_(const LnvAllocator *alloc, const char *path, LnvTextBlob_ **out_blob);
#endif
/* Mapped system font bytes across all engines. No allocator counts these, so tests check here for unmap leaks. Any thread. */
uint64_t lnv_text_mapped_bytes_(void);
void lnv_text_blob_retain_(LnvTextBlob_ *blob);
void lnv_text_blob_release_(LnvTextBlob_ *blob);

/* Let go of the font files that only caches hold: those of the platform part and, on the owner thread, the rasterizer. */
void lnv_text_drop_unused_files_(LnvTextEngine *engine);
/* For lnv_text_plat_trim_files_, with the lock of `files` held: drops the unused ones; returns the new count. */
uint32_t lnv_text_trim_files_(LnvTextEngine *engine, LnvTextCachedFile_ *files, uint32_t count);

LnvResult lnv_text_face_create_(LnvTextEngine *engine, LnvTextBlob_ *blob, uint32_t face_index,
                                const char *override_family, const LnvFontVariation *vars, uint32_t var_count,
                                bool validate_with_ft, LnvFontFace **out_face);
void lnv_text_face_destroy_(LnvTextEngine *engine, LnvFontFace *face);
const LnvFontFace *lnv_text_collection_cache_face_(LnvFontCollection *col, LnvTextBlob_ *blob, uint32_t face_index,
                                                   const char *override_family, const LnvFontVariation *vars,
                                                   uint32_t var_count);

/* ---- CSS matching, variable instantiation & fallback cache (font_match.c) -------------------- */
typedef struct LnvTextMatchResult_ {
    const LnvFontFace *face;
    uint32_t synthesis; /* LNV_FONT_SYNTHETIC_BOLD | LNV_FONT_SYNTHETIC_ITALIC */
} LnvTextMatchResult_;

/* Match best face in `col` for `query` + `lang` + `size_dip` (may return NULL if NO_SYSTEM and empty). */
LnvTextMatchResult_ lnv_text_match_font_(LnvFontCollection *col, const LnvFontQuery *query, const char *lang,
                                         float size_dip);

/* Resolve best face covering a single grapheme cluster (`codepoints[0..cp_count-1]`), using
 * `col`'s app fonts, CSS family list, platform script/lang fallback, emoji fallback, and engine
 * LRU fallback cache (ADR-0005 decision 11). Returns face=NULL if no font covers the cluster. */
LnvTextMatchResult_ lnv_text_resolve_cluster_font_(LnvFontCollection *col, const LnvFontQuery *query, const char *lang,
                                                   float size_dip, const uint32_t *codepoints, uint32_t cp_count);

/* Check whether `face` covers a grapheme cluster (handles VS15/VS16 and ZWJ sequences). */
bool lnv_text_face_covers_cluster_(const LnvFontFace *face, const uint32_t *codepoints, uint32_t cp_count);

/* Classify grapheme cluster presentation per UTS #51 (LNV_TEXT_PRES_*). */
uint32_t lnv_text_classify_cluster_presentation_(const uint32_t *codepoints, uint32_t cp_count);

/* Extract an OpenType `name` table record (e.g. ID 1/16 family, ID 6 PostScript name) as UTF-8. */
bool lnv_text_sfnt_extract_name_id_(const uint8_t *tbl, uint32_t tbl_len, uint16_t want_id,
                                    char *out_utf8, size_t out_cap);
/* UTF-16BE of `len` bytes as UTF-8, as much as fits. Returns whether that is all of it. */
bool lnv_text_utf16be_to_utf8_(const uint8_t *src, uint32_t len, char *out_utf8, size_t out_cap);

/* ---- Lists of font families (font_list.c, RFC-0041 §9.1) -------------------------------------- */
/* 0: `have`, the language of a name, is not for a reader of `want` (BCP 47 both). Otherwise more is better. */
int lnv_text_lang_score_(const char *have, const char *want);
LnvResult lnv_text_family_list_begin_(const LnvAllocator *alloc, LnvFontFamilyList **out_list);
/* `local_name` may be NULL or empty. Names that are too long, and families that are there already, are no error. */
LnvResult lnv_text_family_list_add_(LnvFontFamilyList *list, const char *name, const char *local_name,
                                    LnvFontFamilyFlags flags);
LnvResult lnv_text_family_list_finish_(LnvFontFamilyList *list);

/* ---- Platform font discovery, fallback & SA-script line breaking ----------------------------- */
LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat);
void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc);

/* Add the families of the system to `list`, by names that lnv_text_plat_match_family_ finds. Loads no fonts. */
LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list);

/* Pass the files that have been read to lnv_text_trim_files_. */
void lnv_text_plat_trim_files_(LnvTextPlat_ *plat, LnvTextEngine *engine);

/* Match a family name (or CSS generic family) via the OS font system. Returns true if found. */
bool lnv_text_plat_match_family_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family, uint16_t weight,
                                 LnvFontStyle style, float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                 uint32_t *out_face_index, char *out_family, size_t family_cap);

/* Ask the OS fallback chain for a font covering `codepoints[0..cp_count-1]` in `lang`.
 * When `prefer_monochrome` is true (UTS #51 U+FE0E text presentation), prefer non-color fonts. */
bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, bool prefer_monochrome, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap);

#if defined(_WIN32)
/* Windows DirectWrite named-instance variation axes (KI-2121): read from IDWriteFontFace5 when present. */
#  define LNV_TEXT_PLAT_HAS_VARS_ 1
#  define LNV_TEXT_PLAT_MAX_VARS_ 16u
bool lnv_text_plat_match_family_vars_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family,
                                      uint16_t weight, LnvFontStyle style, float stretch, const char *lang,
                                      LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family,
                                      size_t family_cap, LnvFontVariation *out_vars, uint32_t var_cap,
                                      uint32_t *out_var_count);
bool lnv_text_plat_fallback_cluster_vars_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                          uint32_t cp_count, const char *base_family, uint16_t weight,
                                          LnvFontStyle style, float stretch, const char *lang, bool prefer_monochrome,
                                          LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family,
                                          size_t family_cap, LnvFontVariation *out_vars, uint32_t var_cap,
                                          uint32_t *out_var_count);
void lnv_text_plat_win_set_no_face5_for_test_(LnvTextPlat_ *plat, bool disable);
#endif

/* Optional OS word/line break opportunities for SA scripts (Thai/Lao/Khmer/Myanmar, ADR-0005 #7).
 * Returns true if the platform provided breaks (out_breaks[i] = 1 allows break after codepoints[i]). */
bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks);

/* ---- Glyphs that only the system can draw (Apple, KI-2260) ------------------------------------ */
/* PingFang, the Chinese font of iOS 18 and macOS 15 and later, has its outlines in the table 'hvgl', and the pictures of Apple Color
 * Emoji on iOS are 'emjc': FreeType and HarfBuzz read neither. Core Text gives the outline, which then goes the way of all outlines, and
 * draws the picture. Owner thread. */
#if defined(__APPLE__)
#  define LNV_TEXT_NATIVE_GLYPHS_ 1
#endif

/* A piece of an outline: 1 point for MOVE_TO and LINE_TO, 2 and 3 for the curves, none for CLOSE; x and y of each, 1 is the size of the
 * font, y goes up. */
typedef void (*LnvTextSegmentFn_)(void *user, LnvPathVerb verb, const float *xy);
/* Calls `add` for each piece of the outline of `glyph`; never for a glyph without one. LNV_ERR_NOT_FOUND: not a font of the system. */
LnvResult lnv_text_plat_glyph_path_(LnvTextPlat_ *plat, const LnvFontFace *face, uint32_t glyph, LnvTextSegmentFn_ add, void *user);
/* The picture of `glyph` in the raster buffer of the engine. *out_had_color stays false if it has none. */
LnvResult lnv_text_plat_glyph_picture_(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, float size_px, LnvGlyphBitmap *out,
                                       bool *out_had_color);

/* ---- Engine scratch pool & shaping cache (text_engine.c) ------------------------------------- */
void lnv_text_scratch_acquire_(LnvTextEngine *engine, hb_buffer_t **out_hb, void **out_script_loc);
void lnv_text_scratch_release_(LnvTextEngine *engine, hb_buffer_t *hb, void *script_loc);
void lnv_text_shape_cache_destroy_(LnvTextEngine *engine);
void lnv_text_raster_flush_borrowed_(LnvTextEngine *engine);
/* Owner thread: how many references to `blob` the open FreeType faces hold; close those that alone hold their font. */
uint32_t lnv_text_raster_uses_(const LnvTextEngine *engine, const LnvTextBlob_ *blob);
void lnv_text_raster_drop_unused_(LnvTextEngine *engine);
void lnv_text_raster_destroy_(LnvTextEngine *engine);
LnvResult lnv_text_acquire_ft_face_(LnvTextEngine *engine, const LnvFontFace *face, void **out_ft);
LnvResult lnv_text_ensure_raster_buf_(LnvTextEngine *engine, size_t need_bytes);

/* ---- Color glyph rasterization (color_glyph.c, owner thread only, RFC-0008 §7) --------------- */
LnvResult lnv_text_rasterize_color_(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph,
                                    const LnvGlyphRasterDesc *desc, LnvGlyphBitmap *out_bitmap, bool *out_had_color);
void lnv_text_color_destroy_(LnvTextEngine *engine);

/* ---- UAX #14 line-break helper (layout.c; also exercised by Unicode conformance tests) ------- */
/* Compute UAX #14 break classes (libunibreak LINEBREAK_* values) for UTF-32 codepoints using
 * `lang` and `mode` (NORMAL or STRICT). Does not call platform SA breaker. */
void lnv_text_compute_uax14_breaks_(const uint32_t *cps, size_t cp_count, const char *lang,
                                    LnvTextLineBreak mode, char *out_breaks);

/* Allocator-aware UAX #29 boundary step (boundaries.c; uses `alloc` when non-NULL, KI-116). */
size_t lnv_text_boundary_step_alloc_(const LnvAllocator *alloc, const char *text, size_t len,
                                     size_t offset, const char *lang, bool is_word, bool forward);

/* Internal complexity counters & test hooks (KI-115, KI-116, KI-117). */
typedef LnvResult (*LnvTextPlatFileLoaderFn_)(const LnvAllocator *alloc, const char *path,
                                              LnvTextBlob_ **out_blob, void *user);
void     lnv_text_perf_reset_counters_(void);
void     lnv_text_perf_add_layout_scan_steps_(uint64_t steps);
void     lnv_text_perf_add_boundary_pass_(void);
uint64_t lnv_text_perf_layout_scan_steps_(void);
uint64_t lnv_text_perf_boundary_passes_(void);
bool     lnv_text_color_affine_invert_for_test_(float xx, float xy, float yx, float yy,
                                                float dx, float dy, float out6[6]);
#if defined(__linux__) && !defined(__ANDROID__)
void     lnv_text_plat_set_file_loader_for_test_(LnvTextPlat_ *plat, LnvTextPlatFileLoaderFn_ fn, void *user);
#endif

#if defined(__ANDROID__) || defined(LNV_TEXT_ANDROID_HELPERS_TEST)
/* Bounded Android /system/etc/fonts.xml parser & UTF-32/UTF-16 SA helpers (RFC-0025 §10.1 #5).
 * Exposed internally so host unit tests exercise the exact production code without __ANDROID__. */
#define LNV_AND_FONTS_XML_MAX_BYTES (512u * 1024u)
#define LNV_AND_FONTS_MAX_FAMILIES  512u
#define LNV_AND_FONTS_MAX_FONTS     2048u
#define LNV_AND_FONTS_MAX_ALIASES   512u
#define LNV_AND_FONTS_MAX_DEPTH     16u
#define LNV_AND_FONTS_NAME_MAX      128u
#define LNV_AND_FONTS_LANG_MAX      64u
#define LNV_AND_FONTS_FILE_MAX      192u

typedef struct LnvAndFontEntry_ {
    char filename[LNV_AND_FONTS_FILE_MAX];
    char fallback_for[LNV_AND_FONTS_NAME_MAX];
    uint16_t weight;
    uint16_t face_index;
    bool italic;
    bool has_fallback_for;
} LnvAndFontEntry_;

typedef struct LnvAndFontFamily_ {
    char name[LNV_AND_FONTS_NAME_MAX];
    char lang[LNV_AND_FONTS_LANG_MAX];
    uint32_t first_font;
    uint32_t font_count;
    bool is_fallback;
    bool is_emoji;
} LnvAndFontFamily_;

typedef struct LnvAndFontAlias_ {
    char name[LNV_AND_FONTS_NAME_MAX];
    char to[LNV_AND_FONTS_NAME_MAX];
    uint16_t weight;
} LnvAndFontAlias_;

typedef struct LnvAndFontsTable_ {
    const LnvAllocator *alloc;
    LnvAndFontFamily_ *families;
    uint32_t family_count;
    uint32_t family_cap;
    LnvAndFontEntry_ *fonts;
    uint32_t font_count;
    uint32_t font_cap;
    LnvAndFontAlias_ *aliases;
    uint32_t alias_count;
    uint32_t alias_cap;
} LnvAndFontsTable_;

void      lnv_and_fonts_table_destroy_(LnvAndFontsTable_ *tbl);
LnvResult lnv_and_fonts_xml_parse_(const LnvAllocator *alloc, const char *xml, size_t xml_len,
                                   LnvAndFontsTable_ *out_tbl);
bool      lnv_and_fonts_is_safe_filename_(const char *name);
bool      lnv_and_fonts_lang_matches_(const char *family_langs, const char *want_lang, int *out_score);
const LnvAndFontEntry_ *lnv_and_fonts_table_match_family_(const LnvAndFontsTable_ *tbl, const char *family,
                                                          uint16_t weight, LnvFontStyle style, const char *lang,
                                                          char *out_family, size_t family_cap);
LnvResult lnv_and_fonts_table_list_families_(const LnvAndFontsTable_ *tbl, LnvFontFamilyList *list);
size_t    lnv_and_fonts_table_collect_fallbacks_(const LnvAndFontsTable_ *tbl, uint16_t weight, LnvFontStyle style,
                                                 const char *lang, const char *base_family, bool skip_emoji,
                                                 const LnvAndFontEntry_ **out_entries, size_t max_entries);
bool      lnv_and_utf32_to_utf16_map_(const uint32_t *codepoints, uint32_t cp_count, bool prefer_monochrome,
                                      uint16_t *out_u16, size_t u16_cap, uint32_t *out_u16_to_cp,
                                      size_t *out_u16_len);
void      lnv_and_icu_boundary_to_cp_(const uint32_t *u16_to_cp, size_t u16_len, int32_t boundary_u16,
                                      uint32_t cp_count, uint8_t *out_breaks);
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_TEXT_INTERNAL_H */
