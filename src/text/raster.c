/*
 * Lunivect Text - owner-thread FreeType grayscale rasterization and glyph outlines (RFC-0008 §7).
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H

#include <math.h>
#include <string.h>

/* ---- Owner-thread FreeType face cache -------------------------------------------------------- */

static void rs_apply_variations(FT_Library ft_lib, FT_Face ft_face, const LnvFontFace *face)
{
    FT_MM_Var *mm_var = NULL;
    FT_Fixed stack_coords[16];
    FT_Fixed *coords = stack_coords;
    FT_UInt i;
    uint32_t j;

    if (face->variation_count == 0u || face->variations == NULL || !FT_HAS_MULTIPLE_MASTERS(ft_face)) return;
    if (FT_Get_MM_Var(ft_face, &mm_var) != 0 || mm_var == NULL) return;
    if (mm_var->num_axis == 0u || mm_var->num_axis > 64u) {
        FT_Done_MM_Var(ft_lib, mm_var);
        return;
    }
    if (mm_var->num_axis > 16u) {
        coords = (FT_Fixed *)lnv_alloc(face->blob->alloc, (size_t)mm_var->num_axis * sizeof(FT_Fixed),
                                       LNV_TEXT_ALIGNOF(FT_Fixed));
        if (coords == NULL) {
            FT_Done_MM_Var(ft_lib, mm_var);
            return;
        }
    }
    for (i = 0u; i < mm_var->num_axis; ++i) {
        coords[i] = mm_var->axis[i].def;
        for (j = 0u; j < face->variation_count; ++j) {
            if ((FT_ULong)face->variations[j].tag == mm_var->axis[i].tag) {
                double v = (double)face->variations[j].value * 65536.0;
                if (v < (double)mm_var->axis[i].minimum) v = (double)mm_var->axis[i].minimum;
                if (v > (double)mm_var->axis[i].maximum) v = (double)mm_var->axis[i].maximum;
                coords[i] = (FT_Fixed)llround(v);
            }
        }
    }
    (void)FT_Set_Var_Design_Coordinates(ft_face, mm_var->num_axis, coords);
    if (coords != stack_coords) {
        lnv_free(face->blob->alloc, coords, (size_t)mm_var->num_axis * sizeof(FT_Fixed), LNV_TEXT_ALIGNOF(FT_Fixed));
    }
    FT_Done_MM_Var(ft_lib, mm_var);
}

void lnv_text_raster_flush_borrowed_(LnvTextEngine *engine)
{
    uint32_t i;
    if (engine == NULL) return;
    for (i = 0u; i < LNV_TEXT_FT_CACHE_CAP; ++i) {
        if (engine->ft_cache[i].ft_face != NULL && !engine->ft_cache[i].blob_owned) {
            FT_Done_Face((FT_Face)engine->ft_cache[i].ft_face);
            engine->ft_cache[i].ft_face = NULL;
            engine->ft_cache[i].blob = NULL;
            engine->ft_cache[i].blob_ptr = NULL;
            engine->ft_cache[i].face_id = 0u;
            engine->ft_cache[i].last_use = 0u;
            engine->ft_cache[i].blob_owned = false;
        }
    }
}

LNV_TEXT_ONCE_ uint32_t lnv_text_raster_uses_(const LnvTextEngine *engine, const LnvTextBlob_ *blob)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < LNV_TEXT_FT_CACHE_CAP; ++i) {
        if (engine->ft_cache[i].blob == blob) ++n;
    }
    return n;
}

void lnv_text_raster_drop_unused_(LnvTextEngine *engine)
{
    uint32_t i;
    for (i = 0u; i < LNV_TEXT_FT_CACHE_CAP; ++i) {
        LnvTextBlob_ *blob = engine->ft_cache[i].blob;
        if (blob == NULL ||
            lnv_atomic_load_u32(&blob->refs, LNV_ORDER_ACQUIRE) != lnv_text_raster_uses_(engine, blob)) {
            continue;
        }
        FT_Done_Face((FT_Face)engine->ft_cache[i].ft_face);
        memset(&engine->ft_cache[i], 0, sizeof(engine->ft_cache[i]));
        lnv_text_blob_release_(blob);
    }
}

static LnvResult rs_acquire_ft_face(LnvTextEngine *engine, const LnvFontFace *face, FT_Face *out_ft)
{
    uint32_t i, victim = 0u, gen;
    uint64_t oldest = UINT64_MAX;
    FT_Face ft_face = NULL;
    FT_Error fterr;

    *out_ft = NULL;
    if (engine->ft_lib == NULL || face == NULL || face->blob == NULL || face->blob->data == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Any collection teardown bumps ft_cache_gen so borrowed-buffer FT_Face entries are never reused
     * after the caller releases a collection and frees its borrowed memory (RFC-0008 §2). Files that
     * only the caches still hold go, too (KI-2113). */
    gen = lnv_atomic_load_u32(&engine->ft_cache_gen, LNV_ORDER_ACQUIRE);
    if (gen != engine->ft_cache_seen_gen) {
        lnv_text_raster_flush_borrowed_(engine);
        lnv_text_drop_unused_files_(engine);
        engine->ft_cache_seen_gen = gen;
    }

    for (i = 0u; i < LNV_TEXT_FT_CACHE_CAP; ++i) {
        if (engine->ft_cache[i].ft_face != NULL && engine->ft_cache[i].face_id == face->id &&
            engine->ft_cache[i].blob_ptr == face->blob) {
            engine->ft_cache[i].last_use = ++engine->ft_cache_tick;
            *out_ft = (FT_Face)engine->ft_cache[i].ft_face;
            return LNV_OK;
        }
        if (engine->ft_cache[i].ft_face == NULL) {
            victim = i;
            oldest = 0u;
        } else if (engine->ft_cache[i].last_use < oldest) {
            oldest = engine->ft_cache[i].last_use;
            victim = i;
        }
    }

    fterr = FT_New_Memory_Face((FT_Library)engine->ft_lib, (const FT_Byte *)face->blob->data,
                               (FT_Long)face->blob->size, (FT_Long)face->face_index, &ft_face);
    if (fterr != 0 || ft_face == NULL) {
        return LNV_ERR_INVALID_DATA;
    }
    rs_apply_variations((FT_Library)engine->ft_lib, ft_face, face);

    if (engine->ft_cache[victim].ft_face != NULL) {
        FT_Done_Face((FT_Face)engine->ft_cache[victim].ft_face);
        if (engine->ft_cache[victim].blob != NULL) {
            lnv_text_blob_release_(engine->ft_cache[victim].blob);
        }
    }
    if (face->blob->owned) {
        lnv_text_blob_retain_(face->blob);
        engine->ft_cache[victim].blob = face->blob;
    } else {
        engine->ft_cache[victim].blob = NULL;
    }
    engine->ft_cache[victim].face_id = face->id;
    engine->ft_cache[victim].blob_ptr = face->blob;
    engine->ft_cache[victim].blob_owned = face->blob->owned;
    engine->ft_cache[victim].ft_face = (void *)ft_face;
    engine->ft_cache[victim].last_use = ++engine->ft_cache_tick;

    *out_ft = ft_face;
    return LNV_OK;
}

LnvResult lnv_text_acquire_ft_face_(LnvTextEngine *engine, const LnvFontFace *face, void **out_ft)
{
    FT_Face ft = NULL;
    LnvResult r;
    *out_ft = NULL;
    r = rs_acquire_ft_face(engine, face, &ft);
    if (r == LNV_OK) *out_ft = (void *)ft;
    return r;
}

LnvResult lnv_text_ensure_raster_buf_(LnvTextEngine *engine, size_t need_bytes)
{
    if (need_bytes <= engine->raster_buf_cap) return LNV_OK;
    {
        size_t nc = engine->raster_buf_cap == 0u ? 4096u : engine->raster_buf_cap;
        uint8_t *nb;
        while (nc < need_bytes) {
            if (nc > SIZE_MAX / 2u) {
                nc = need_bytes;
                break;
            }
            nc *= 2u;
        }
        nb = (uint8_t *)lnv_alloc(engine->alloc, nc, 16u);
        if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (engine->raster_buf != NULL) {
            lnv_free(engine->alloc, engine->raster_buf, engine->raster_buf_cap, 16u);
        }
        engine->raster_buf = nb;
        engine->raster_buf_cap = nc;
    }
    return LNV_OK;
}

void lnv_text_raster_destroy_(LnvTextEngine *engine)
{
    uint32_t i;
    if (engine == NULL) return;
    lnv_text_color_destroy_(engine);
    for (i = 0u; i < LNV_TEXT_FT_CACHE_CAP; ++i) {
        if (engine->ft_cache[i].ft_face != NULL) {
            FT_Done_Face((FT_Face)engine->ft_cache[i].ft_face);
            if (engine->ft_cache[i].blob != NULL) {
                lnv_text_blob_release_(engine->ft_cache[i].blob);
            }
            engine->ft_cache[i].ft_face = NULL;
            engine->ft_cache[i].blob = NULL;
            engine->ft_cache[i].blob_ptr = NULL;
            engine->ft_cache[i].blob_owned = false;
            engine->ft_cache[i].face_id = 0u;
        }
    }
    if (engine->raster_buf != NULL && engine->raster_buf_cap > 0u) {
        lnv_free(engine->alloc, engine->raster_buf, engine->raster_buf_cap, 16u);
        engine->raster_buf = NULL;
        engine->raster_buf_cap = 0u;
    }
    if (engine->outline_verbs != NULL && engine->outline_verb_cap > 0u) {
        lnv_free(engine->alloc, engine->outline_verbs, (size_t)engine->outline_verb_cap * sizeof(LnvPathVerb),
                 LNV_TEXT_ALIGNOF(LnvPathVerb));
        engine->outline_verbs = NULL;
        engine->outline_verb_cap = 0u;
    }
    if (engine->outline_points != NULL && engine->outline_point_cap > 0u) {
        lnv_free(engine->alloc, engine->outline_points, (size_t)engine->outline_point_cap * sizeof(LnvVec2),
                 LNV_TEXT_ALIGNOF(LnvVec2));
        engine->outline_points = NULL;
        engine->outline_point_cap = 0u;
    }
}

static void rs_apply_synthesis_outline(FT_Outline *outline, float size_px, uint32_t synthesis)
{
    if ((synthesis & LNV_FONT_SYNTHETIC_BOLD) != 0u) {
        FT_Pos strength = (FT_Pos)lroundf(size_px * 64.0f / 24.0f);
        if (strength < 16) strength = 16;
        (void)FT_Outline_Embolden(outline, strength);
    }
    if ((synthesis & LNV_FONT_SYNTHETIC_ITALIC) != 0u) {
        /* 12 degree oblique shear: tan(12 deg) = 0.21255656 -> 13930 / 65536 */
        FT_Matrix slant;
        slant.xx = 0x10000L;
        slant.xy = 13930L;
        slant.yx = 0L;
        slant.yy = 0x10000L;
        FT_Outline_Transform(outline, &slant);
    }
}

/* ---- Grayscale glyph rasterization (RFC-0008 §7) --------------------------------------------- */

LNV_STATIC_ASSERT(LNV_GLYPH_RASTER_DESC_SIZE_1_0 <= sizeof(LnvGlyphRasterDesc),
                  "RFC-0021: frozen 1.0 baseline must never exceed current sizeof");
/* Pre-1.0 baseline check only: remove when appending 1.1+ fields; NEVER modify LNV_GLYPH_RASTER_DESC_SIZE_1_0. */
LNV_STATIC_ASSERT(LNV_GLYPH_RASTER_DESC_SIZE_1_0 == sizeof(LnvGlyphRasterDesc),
                  "RFC-0021 1.0 baseline: remove when appending 1.1+ fields; do not modify LNV_GLYPH_RASTER_DESC_SIZE_1_0");

LnvResult lnv_text_rasterize_glyph(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph,
                                   const LnvGlyphRasterDesc *desc, LnvGlyphBitmap *out_bitmap)
{
    FT_Face ft_face = NULL;
    FT_Int32 load_flags;
    FT_Error fterr;
    FT_F26Dot6 char_size;
    LnvResult res;
    uint32_t w, h, y, x;
    size_t need_bytes = 0u;

    if (out_bitmap != NULL) memset(out_bitmap, 0, sizeof(*out_bitmap));
    if (engine == NULL || face == NULL || desc == NULL || out_bitmap == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->size < LNV_GLYPH_RASTER_DESC_SIZE_1_0) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_text_rasterize_glyph: desc->size %u is too small", (unsigned)desc->size);
    }
    if (face->owner_engine != engine) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_text_rasterize_glyph: face does not belong to this engine");
    }
    if (lnv_thread_current_id() != engine->owner_thread) {
        return lnv_text_fail_(engine, LNV_ERR_WRONG_THREAD, "lnv_text_rasterize_glyph: must run on engine owner thread");
    }
    if (isnan(desc->size_px) || isinf(desc->size_px) || !(desc->size_px > 0.0f)) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_rasterize_glyph: invalid size_px");
    }
    if (desc->size_px > LNV_TEXT_MAX_RASTER_PX) {
        return lnv_text_fail_(engine, LNV_ERR_LIMIT_EXCEEDED,
                              "lnv_text_rasterize_glyph: size_px %.2f exceeds %.0f", (double)desc->size_px,
                              (double)LNV_TEXT_MAX_RASTER_PX);
    }
    if (desc->subpixel_x > 3u || (desc->mode != LNV_GLYPH_RASTER_GRAY && desc->mode != LNV_GLYPH_RASTER_COLOR) ||
        desc->hinting > LNV_GLYPH_HINTING_LIGHT ||
        (desc->synthesis & ~(uint32_t)(LNV_FONT_SYNTHETIC_BOLD | LNV_FONT_SYNTHETIC_ITALIC)) != 0u) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_rasterize_glyph: invalid raster desc field");
    }

    if (desc->mode == LNV_GLYPH_RASTER_COLOR) {
        bool had_color = false;
        res = lnv_text_rasterize_color_(engine, face, glyph, desc, out_bitmap, &had_color);
        if (res != LNV_OK) {
            memset(out_bitmap, 0, sizeof(*out_bitmap));
            return res;
        }
        if (had_color) return LNV_OK;
        /* Glyph has no color data: fall back to GRAY (format A8, honoring hinting & subpixel_x). */
    }

    res = rs_acquire_ft_face(engine, face, &ft_face);
    if (res != LNV_OK) return res;

    char_size = (FT_F26Dot6)lroundf(desc->size_px * 64.0f);
    if (char_size < 64) char_size = 64;
    fterr = FT_Set_Char_Size(ft_face, 0, char_size, 72u, 72u);
    if (fterr != 0) return LNV_ERR_INVALID_DATA;

    load_flags = (desc->hinting == LNV_GLYPH_HINTING_LIGHT) ? FT_LOAD_TARGET_LIGHT : FT_LOAD_NO_HINTING;
    fterr = FT_Load_Glyph(ft_face, (FT_UInt)glyph, load_flags);
    if (fterr != 0) return LNV_ERR_INVALID_DATA;

    if (ft_face->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
        rs_apply_synthesis_outline(&ft_face->glyph->outline, desc->size_px, desc->synthesis);
        if (desc->subpixel_x > 0u) {
            FT_Outline_Translate(&ft_face->glyph->outline, (FT_Pos)(desc->subpixel_x * 16u), 0);
        }
        fterr = FT_Render_Glyph(ft_face->glyph, FT_RENDER_MODE_NORMAL);
        if (fterr != 0) return LNV_ERR_INVALID_DATA;
    } else if (ft_face->glyph->format != FT_GLYPH_FORMAT_BITMAP) {
        return LNV_ERR_INVALID_DATA;
    }

    w = (uint32_t)ft_face->glyph->bitmap.width;
    h = (uint32_t)ft_face->glyph->bitmap.rows;
    if (w == 0u || h == 0u || ft_face->glyph->bitmap.buffer == NULL) {
        /* Blank glyph (e.g. space) */
        out_bitmap->format = LNV_GLYPH_BITMAP_A8;
        out_bitmap->flags = 0u;
        return LNV_OK;
    }
    if (lnv_mul_overflow_size((size_t)w, (size_t)h, &need_bytes)) return LNV_ERR_OUT_OF_MEMORY;
    res = lnv_text_ensure_raster_buf_(engine, need_bytes);
    if (res != LNV_OK) return res;

    {
        const FT_Bitmap *bm = &ft_face->glyph->bitmap;
        int src_pitch = bm->pitch;
        int abs_pitch = src_pitch < 0 ? -src_pitch : src_pitch;
        for (y = 0u; y < h; ++y) {
            uint32_t src_row = (src_pitch < 0) ? (h - 1u - y) : y;
            const uint8_t *src = bm->buffer + (size_t)src_row * (size_t)abs_pitch;
            uint8_t *dst = engine->raster_buf + (size_t)y * (size_t)w;
            if (bm->pixel_mode == FT_PIXEL_MODE_GRAY) {
                memcpy(dst, src, w);
            } else if (bm->pixel_mode == FT_PIXEL_MODE_MONO) {
                for (x = 0u; x < w; ++x) {
                    dst[x] = ((src[x >> 3] & (0x80u >> (x & 7u))) != 0u) ? 255u : 0u;
                }
            } else if (bm->pixel_mode == FT_PIXEL_MODE_BGRA) {
                for (x = 0u; x < w; ++x) {
                    dst[x] = src[x * 4u + 3u];
                }
            } else {
                memset(dst, 0, w);
            }
        }
    }

    out_bitmap->width = w;
    out_bitmap->height = h;
    out_bitmap->left = (int32_t)ft_face->glyph->bitmap_left;
    out_bitmap->top = (int32_t)ft_face->glyph->bitmap_top;
    out_bitmap->pitch = w;
    out_bitmap->pixels = engine->raster_buf;
    out_bitmap->format = LNV_GLYPH_BITMAP_A8;
    out_bitmap->flags = 0u;
    return LNV_OK;
}

/* ---- Glyph outline extraction via FT_Outline_Decompose (RFC-0008 §7) ------------------------- */

typedef struct RsOutlineCtx_ {
    LnvTextEngine *engine;
    uint32_t verb_count;
    uint32_t point_count;
    float scale; /* converts FreeType 26.6 fixed-point to output units */
    bool in_contour;
    bool oom;
} RsOutlineCtx_;

static bool rs_outline_push_verb(RsOutlineCtx_ *c, LnvPathVerb verb)
{
    LnvTextEngine *e = c->engine;
    if (c->oom) return false;
    if (c->verb_count == e->outline_verb_cap) {
        uint32_t nc = e->outline_verb_cap == 0u ? 64u : e->outline_verb_cap * 2u;
        size_t ob = (size_t)e->outline_verb_cap * sizeof(LnvPathVerb);
        size_t nb = 0u;
        LnvPathVerb *na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvPathVerb), &nb)) {
            c->oom = true;
            return false;
        }
        na = (LnvPathVerb *)lnv_alloc(e->alloc, nb, LNV_TEXT_ALIGNOF(LnvPathVerb));
        if (na == NULL) {
            c->oom = true;
            return false;
        }
        if (e->outline_verbs != NULL) {
            memcpy(na, e->outline_verbs, ob);
            lnv_free(e->alloc, e->outline_verbs, ob, LNV_TEXT_ALIGNOF(LnvPathVerb));
        }
        e->outline_verbs = na;
        e->outline_verb_cap = nc;
    }
    e->outline_verbs[c->verb_count++] = verb;
    return true;
}

static bool rs_outline_push_pt(RsOutlineCtx_ *c, const FT_Vector *pt)
{
    LnvTextEngine *e = c->engine;
    if (c->oom) return false;
    if (c->point_count == e->outline_point_cap) {
        uint32_t nc = e->outline_point_cap == 0u ? 128u : e->outline_point_cap * 2u;
        size_t ob = (size_t)e->outline_point_cap * sizeof(LnvVec2);
        size_t nb = 0u;
        LnvVec2 *na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvVec2), &nb)) {
            c->oom = true;
            return false;
        }
        na = (LnvVec2 *)lnv_alloc(e->alloc, nb, LNV_TEXT_ALIGNOF(LnvVec2));
        if (na == NULL) {
            c->oom = true;
            return false;
        }
        if (e->outline_points != NULL) {
            memcpy(na, e->outline_points, ob);
            lnv_free(e->alloc, e->outline_points, ob, LNV_TEXT_ALIGNOF(LnvVec2));
        }
        e->outline_points = na;
        e->outline_point_cap = nc;
    }
    /* Flip y: FreeType outline is y-up, Lunivect path output is y-down (RFC-0008 §7). */
    e->outline_points[c->point_count++] = lnv_vec2((float)pt->x * c->scale, -(float)pt->y * c->scale);
    return true;
}

static int rs_cb_move_to(const FT_Vector *to, void *user)
{
    RsOutlineCtx_ *c = (RsOutlineCtx_ *)user;
    if (c->in_contour) {
        if (!rs_outline_push_verb(c, LNV_PATH_CLOSE)) return 1;
    }
    if (!rs_outline_push_verb(c, LNV_PATH_MOVE_TO) || !rs_outline_push_pt(c, to)) return 1;
    c->in_contour = true;
    return 0;
}

static int rs_cb_line_to(const FT_Vector *to, void *user)
{
    RsOutlineCtx_ *c = (RsOutlineCtx_ *)user;
    if (!rs_outline_push_verb(c, LNV_PATH_LINE_TO) || !rs_outline_push_pt(c, to)) return 1;
    return 0;
}

static int rs_cb_conic_to(const FT_Vector *ctrl, const FT_Vector *to, void *user)
{
    RsOutlineCtx_ *c = (RsOutlineCtx_ *)user;
    if (!rs_outline_push_verb(c, LNV_PATH_QUAD_TO) || !rs_outline_push_pt(c, ctrl) || !rs_outline_push_pt(c, to)) {
        return 1;
    }
    return 0;
}

static int rs_cb_cubic_to(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *user)
{
    RsOutlineCtx_ *c = (RsOutlineCtx_ *)user;
    if (!rs_outline_push_verb(c, LNV_PATH_CUBIC_TO) || !rs_outline_push_pt(c, c1) || !rs_outline_push_pt(c, c2) ||
        !rs_outline_push_pt(c, to)) {
        return 1;
    }
    return 0;
}

LnvResult lnv_text_glyph_outline(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, float size,
                                 uint32_t synthesis, LnvPathData *out_path)
{
    FT_Face ft_face = NULL;
    FT_Outline_Funcs funcs;
    FT_Error fterr;
    LnvResult res;
    float load_size;
    RsOutlineCtx_ ctx;

    if (out_path != NULL) memset(out_path, 0, sizeof(*out_path));
    if (engine == NULL || face == NULL || out_path == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (face->owner_engine != engine) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_text_glyph_outline: face does not belong to this engine");
    }
    if (lnv_thread_current_id() != engine->owner_thread) {
        return lnv_text_fail_(engine, LNV_ERR_WRONG_THREAD, "lnv_text_glyph_outline: must run on engine owner thread");
    }
    if (isnan(size) || isinf(size) || !(size > 0.0f) ||
        (synthesis & ~(uint32_t)(LNV_FONT_SYNTHETIC_BOLD | LNV_FONT_SYNTHETIC_ITALIC)) != 0u) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_glyph_outline: invalid size or synthesis");
    }

    res = rs_acquire_ft_face(engine, face, &ft_face);
    if (res != LNV_OK) return res;

    /* Load at [1, 1024] px and scale to `size`: 1024 prevents 26.6 fixed-point overflow at very
     * large display sizes, and FreeType silently loads anything below 1 px at 1 px. */
    load_size = size > 1024.0f ? 1024.0f : (size < 1.0f ? 1.0f : size);
    fterr = FT_Set_Char_Size(ft_face, 0, (FT_F26Dot6)lroundf(load_size * 64.0f), 72u, 72u);
    if (fterr != 0) return LNV_ERR_INVALID_DATA;

    fterr = FT_Load_Glyph(ft_face, (FT_UInt)glyph, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP);
    if (fterr != 0) return LNV_ERR_INVALID_DATA;
    if (ft_face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) {
        return LNV_ERR_NOT_FOUND;
    }

    rs_apply_synthesis_outline(&ft_face->glyph->outline, load_size, synthesis);

    memset(&ctx, 0, sizeof(ctx));
    ctx.engine = engine;
    ctx.scale = (size / load_size) * (1.0f / 64.0f);

    memset(&funcs, 0, sizeof(funcs));
    funcs.move_to = rs_cb_move_to;
    funcs.line_to = rs_cb_line_to;
    funcs.conic_to = rs_cb_conic_to;
    funcs.cubic_to = rs_cb_cubic_to;

    fterr = FT_Outline_Decompose(&ft_face->glyph->outline, &funcs, &ctx);
    if (ctx.oom) return LNV_ERR_OUT_OF_MEMORY;
    if (fterr != 0) return LNV_ERR_INVALID_DATA;

    if (ctx.in_contour) {
        if (!rs_outline_push_verb(&ctx, LNV_PATH_CLOSE)) return LNV_ERR_OUT_OF_MEMORY;
    }

    out_path->verbs = ctx.verb_count > 0u ? engine->outline_verbs : NULL;
    out_path->verb_count = ctx.verb_count;
    out_path->points = ctx.point_count > 0u ? engine->outline_points : NULL;
    out_path->point_count = ctx.point_count;
    return LNV_OK;
}
