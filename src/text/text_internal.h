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
#define LNV_TEXT_FACE_BLOCK_CAP 32u

typedef struct LnvTextPlat_ LnvTextPlat_;

/* Refcounted immutable font byte blob (shared by faces in a TTC or across collections). */
typedef struct LnvTextBlob_ {
    const LnvAllocator *alloc;
    const uint8_t *data;
    size_t size;
    size_t alloc_size;
    size_t alloc_align;
    bool owned;
    uint64_t content_hash;
    LnvAtomicU32 refs;
    hb_blob_t *hb_blob;
} LnvTextBlob_;

struct LnvFontFace {
    uint32_t id;
    LnvTextBlob_ *blob;
    uint32_t face_index;
    char family[128];
    uint16_t weight;             /* 1..1000 */
    LnvFontStyle style;
    float stretch;               /* percent, e.g. 100.0 */
    bool is_variable;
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
    LnvFontCollection *system_ref; /* retained ref to engine->system_fonts when !no_system */
    LnvMutex dynamic_lock;
    LnvTextFaceBlock_ *dynamic_head;
};

typedef struct LnvTextFaceIdEntry_ {
    uint64_t blob_hash;
    uint32_t face_index;
    uint64_t var_hash;
    uint32_t face_id;
} LnvTextFaceIdEntry_;

typedef struct LnvTextFallbackKey_ {
    uint64_t collection_id;
    uint64_t cluster_hash;
    uint64_t query_hash;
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
    uint32_t next_face_id;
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

    /* Deferred FT_Face cleanup queue (populated on any thread, drained on owner_thread) */
    void **retired_ft_faces;
    uint32_t retired_ft_count;
    uint32_t retired_ft_cap;

    LnvTextPlat_ *plat;
    LnvFontCollection *system_fonts;
};

/* ---- Common allocator & error helpers -------------------------------------------------------- */
void *lnv_text_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align);
LnvResult lnv_text_fail_(LnvTextEngine *e, LnvResult err, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
void lnv_text_init_unibreak_once_(void);

/* ---- Blob & face helpers (text_engine.c) ----------------------------------------------------- */
LnvResult lnv_text_blob_create_owned_(const LnvAllocator *alloc, uint8_t *data, size_t size, LnvTextBlob_ **out_blob);
LnvResult lnv_text_blob_create_borrowed_(const LnvAllocator *alloc, const void *data, size_t size,
                                         LnvTextBlob_ **out_blob);
LnvResult lnv_text_blob_from_file_(const LnvAllocator *alloc, const char *path, LnvTextBlob_ **out_blob);
void lnv_text_blob_retain_(LnvTextBlob_ *blob);
void lnv_text_blob_release_(LnvTextBlob_ *blob);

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

/* ---- Platform font discovery, fallback & SA-script line breaking ----------------------------- */
LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat);
void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc);

/* Match a family name (or CSS generic family) via the OS font system. Returns true if found. */
bool lnv_text_plat_match_family_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family, uint16_t weight,
                                 LnvFontStyle style, float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                 uint32_t *out_face_index, char *out_family, size_t family_cap);

/* Ask the OS fallback chain for a font covering `codepoints[0..cp_count-1]` in `lang`. */
bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap);

/* Optional OS word/line break opportunities for SA scripts (Thai/Lao/Khmer/Myanmar, ADR-0005 #7).
 * Returns true if the platform provided breaks (out_breaks[i] = 1 allows break after codepoints[i]). */
bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks);

LNV_EXTERN_C_END

#endif /* LUNIVECT_TEXT_INTERNAL_H */
