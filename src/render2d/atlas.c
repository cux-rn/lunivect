/*
 * Lunivect Render2D - texture-array atlas packer, image lifecycle, deferred upload & recovery.
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include "lunivect/core/overflow.h"

/* ---- Free-rect guillotine packer with coalescing --------------------------------------------- */

static uint32_t r2d_atlas_fmt_index(LnvRender2DImageFormat fmt)
{
    return fmt == LNV_RENDER2D_IMAGE_A8 ? LNV_R2D_ATLAS_FMT_A8 : LNV_R2D_ATLAS_FMT_RGBA8;
}

static uint32_t r2d_image_bpp(LnvRender2DImageFormat fmt)
{
    return fmt == LNV_RENDER2D_IMAGE_A8 ? 1u : fmt == LNV_RENDER2D_IMAGE_RGBA16F ? 8u : 4u;
}

static LnvResult r2d_page_push_free(LnvRender2D *r, LnvR2dAtlasPage_ *p, LnvR2dFreeRect_ fr)
{
    if (fr.w == 0u || fr.h == 0u) return LNV_OK;
    if (p->free_count == p->free_cap) {
        uint32_t new_cap = p->free_cap == 0u ? 16u : p->free_cap * 2u;
        size_t bytes = 0;
        LnvR2dFreeRect_ *grown;
        if (new_cap < p->free_cap || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dFreeRect_), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        grown = (LnvR2dFreeRect_ *)lnv_realloc(r->alloc, p->free_rects,
                                               (size_t)p->free_cap * sizeof(LnvR2dFreeRect_), bytes,
                                               LNV_R2D_ALIGNOF(LnvR2dFreeRect_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        p->free_rects = grown;
        p->free_cap = new_cap;
    }
    p->free_rects[p->free_count++] = fr;
    return LNV_OK;
}

static void r2d_page_coalesce(LnvR2dAtlasPage_ *p)
{
    bool merged = true;
    while (merged) {
        uint32_t i, j;
        merged = false;
        for (i = 0u; i < p->free_count && !merged; ++i) {
            for (j = i + 1u; j < p->free_count; ++j) {
                LnvR2dFreeRect_ *a = &p->free_rects[i];
                LnvR2dFreeRect_ *b = &p->free_rects[j];
                if (a->x == b->x && a->w == b->w) {
                    if ((uint32_t)a->y + (uint32_t)a->h == (uint32_t)b->y) {
                        a->h = (uint16_t)(a->h + b->h);
                        p->free_rects[j] = p->free_rects[--p->free_count];
                        merged = true;
                        break;
                    }
                    if ((uint32_t)b->y + (uint32_t)b->h == (uint32_t)a->y) {
                        a->y = b->y;
                        a->h = (uint16_t)(a->h + b->h);
                        p->free_rects[j] = p->free_rects[--p->free_count];
                        merged = true;
                        break;
                    }
                }
                if (a->y == b->y && a->h == b->h) {
                    if ((uint32_t)a->x + (uint32_t)a->w == (uint32_t)b->x) {
                        a->w = (uint16_t)(a->w + b->w);
                        p->free_rects[j] = p->free_rects[--p->free_count];
                        merged = true;
                        break;
                    }
                    if ((uint32_t)b->x + (uint32_t)b->w == (uint32_t)a->x) {
                        a->x = b->x;
                        a->w = (uint16_t)(a->w + b->w);
                        p->free_rects[j] = p->free_rects[--p->free_count];
                        merged = true;
                        break;
                    }
                }
            }
        }
    }
}

static bool r2d_page_try_alloc(LnvRender2D *r, LnvR2dAtlasPage_ *p, uint16_t rw, uint16_t rh,
                               uint16_t *out_x, uint16_t *out_y, LnvResult *out_err)
{
    uint32_t best_idx = UINT32_MAX;
    uint32_t best_short = UINT32_MAX;
    uint32_t best_long = UINT32_MAX;
    uint32_t i;
    LnvR2dFreeRect_ chosen, s0, s1;
    uint16_t rem_w, rem_h;

    *out_err = LNV_OK;
    for (i = 0u; i < p->free_count; ++i) {
        const LnvR2dFreeRect_ *fr = &p->free_rects[i];
        if (fr->w >= rw && fr->h >= rh) {
            uint32_t lw = (uint32_t)(fr->w - rw);
            uint32_t lh = (uint32_t)(fr->h - rh);
            uint32_t sh = lw < lh ? lw : lh;
            uint32_t lg = lw > lh ? lw : lh;
            if (sh < best_short || (sh == best_short && lg < best_long)) {
                best_short = sh;
                best_long = lg;
                best_idx = i;
            }
        }
    }
    if (best_idx == UINT32_MAX) return false;

    uint32_t saved_free_count = p->free_count;
    chosen = p->free_rects[best_idx];
    p->free_rects[best_idx] = p->free_rects[--p->free_count];

    rem_w = (uint16_t)(chosen.w - rw);
    rem_h = (uint16_t)(chosen.h - rh);
    /* Split along shorter leftover axis to keep large contiguous free rectangles. */
    if (rem_w <= rem_h) {
        /* Horizontal split: right strip of height rh, full-width bottom rect of height rem_h. */
        s0.x = (uint16_t)(chosen.x + rw); s0.y = chosen.y; s0.w = rem_w; s0.h = rh;
        s1.x = chosen.x; s1.y = (uint16_t)(chosen.y + rh); s1.w = chosen.w; s1.h = rem_h;
    } else {
        /* Vertical split: bottom strip of width rw, full-height right rect of width rem_w. */
        s0.x = chosen.x; s0.y = (uint16_t)(chosen.y + rh); s0.w = rw; s0.h = rem_h;
        s1.x = (uint16_t)(chosen.x + rw); s1.y = chosen.y; s1.w = rem_w; s1.h = chosen.h;
    }

    if (r2d_page_push_free(r, p, s0) != LNV_OK || r2d_page_push_free(r, p, s1) != LNV_OK) {
        /* Roll back any pushed s0 and restore chosen into its original slot without allocating (28#10). */
        p->free_count = saved_free_count;
        p->free_rects[saved_free_count - 1u] = p->free_rects[best_idx];
        p->free_rects[best_idx] = chosen;
        *out_err = LNV_ERR_OUT_OF_MEMORY;
        return false;
    }

    p->live_allocs++;
    *out_x = chosen.x;
    *out_y = chosen.y;
    return true;
}

static void r2d_page_free_rect(LnvRender2D *r, LnvR2dAtlasPage_ *p, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    LnvR2dFreeRect_ fr;
    fr.x = x; fr.y = y; fr.w = w; fr.h = h;
    if (p->live_allocs > 0u) p->live_allocs--;
    if (p->live_allocs == 0u && p->initialized) {
        /* Fast exact reset when the entire page is empty again (zero fragmentation, zero alloc). */
        p->free_count = 1u;
        p->free_rects[0].x = 0u;
        p->free_rects[0].y = 0u;
        p->free_rects[0].w = (uint16_t)r->atlas_page_size;
        p->free_rects[0].h = (uint16_t)r->atlas_page_size;
        return;
    }
    if (r2d_page_push_free(r, p, fr) == LNV_OK) {
        r2d_page_coalesce(p);
    }
}

static LnvResult r2d_atlas_create_array(LnvRender2D *r, LnvRender2DImageFormat fmt, uint32_t arr_idx)
{
    uint32_t fi = r2d_atlas_fmt_index(fmt);
    LnvR2dAtlasPool_ *pool = &r->atlases[fi];
    LnvR2dAtlasArray_ *arr = &pool->arrays[arr_idx];
    uint32_t layers = (fmt == LNV_RENDER2D_IMAGE_A8) ? r->atlas_layers_a8 : r->atlas_layers_rgba;
    uint32_t bpp = r2d_image_bpp(fmt);
    uint32_t page_sz = r->atlas_page_size;
    size_t page_bytes = 0, pages_bytes = 0;
    uint8_t *zero_page = NULL;
    LnvGpuTextureData *init_layers = NULL;
    LnvGpuTextureDesc td;
    uint32_t i;
    LnvResult res;

    if (lnv_mul_overflow_size((size_t)page_sz * (size_t)page_sz, (size_t)bpp, &page_bytes) ||
        lnv_mul_overflow_size((size_t)layers, sizeof(LnvR2dAtlasPage_), &pages_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    arr->pages = (LnvR2dAtlasPage_ *)lnv_r2d_alloc_zero_(r->alloc, pages_bytes, LNV_R2D_ALIGNOF(LnvR2dAtlasPage_));
    zero_page = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, page_bytes, 16u);
    init_layers = (LnvGpuTextureData *)lnv_r2d_alloc_zero_(r->alloc, (size_t)layers * sizeof(LnvGpuTextureData),
                                                           LNV_R2D_ALIGNOF(LnvGpuTextureData));
    if (arr->pages == NULL || zero_page == NULL || init_layers == NULL) {
        if (init_layers != NULL) lnv_free(r->alloc, init_layers, (size_t)layers * sizeof(LnvGpuTextureData),
                                          LNV_R2D_ALIGNOF(LnvGpuTextureData));
        if (zero_page != NULL) lnv_free(r->alloc, zero_page, page_bytes, 16u);
        if (arr->pages != NULL) {
            lnv_free(r->alloc, arr->pages, pages_bytes, LNV_R2D_ALIGNOF(LnvR2dAtlasPage_));
            arr->pages = NULL;
        }
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (i = 0u; i < layers; ++i) {
        init_layers[i].data = zero_page;
        init_layers[i].row_pitch = page_sz * bpp;
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = (fmt == LNV_RENDER2D_IMAGE_A8) ? LNV_GPU_FORMAT_R8_UNORM : LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = page_sz;
    td.height = page_sz;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = layers;
    td.debug_name = (fmt == LNV_RENDER2D_IMAGE_A8) ? "render2d.atlas_a8" : "render2d.atlas_rgba8";

    res = lnv_gpu_texture_create(r->device, &td, init_layers, &arr->tex);
    lnv_free(r->alloc, init_layers, (size_t)layers * sizeof(LnvGpuTextureData), LNV_R2D_ALIGNOF(LnvGpuTextureData));
    lnv_free(r->alloc, zero_page, page_bytes, 16u);
    if (res != LNV_OK) {
        lnv_free(r->alloc, arr->pages, pages_bytes, LNV_R2D_ALIGNOF(LnvR2dAtlasPage_));
        arr->pages = NULL;
        return res;
    }

    arr->layer_count = layers;
    pool->array_count = arr_idx + 1u;
    return LNV_OK;
}

static uint32_t r2d_atlas_total_pages(const LnvRender2D *r, uint32_t fmt_idx)
{
    uint32_t layers = (fmt_idx == LNV_R2D_ATLAS_FMT_A8) ? r->atlas_layers_a8 : r->atlas_layers_rgba;
    uint32_t total = layers * r->atlas_max_arrays;
    return total > 0u ? total : 1u;
}

static uint32_t r2d_atlas_glyph_page_limit(const LnvRender2D *r, uint32_t fmt_idx)
{
    uint32_t half = r2d_atlas_total_pages(r, fmt_idx) / 2u;
    return half >= 1u ? half : 1u;
}

static void r2d_atlas_count_pages(const LnvR2dAtlasPool_ *pool, uint32_t *out_img, uint32_t *out_glyph)
{
    uint32_t a, l, img = 0u, gl = 0u;
    for (a = 0u; a < pool->array_count; ++a) {
        const LnvR2dAtlasArray_ *arr = &pool->arrays[a];
        for (l = 0u; l < arr->layer_count; ++l) {
            if (!arr->pages[l].initialized) continue;
            if (arr->pages[l].is_glyph_page) gl++;
            else img++;
        }
    }
    *out_img = img;
    *out_glyph = gl;
}

static LnvResult r2d_atlas_alloc_slot(LnvRender2D *r, LnvRender2DImageFormat fmt, uint16_t rw, uint16_t rh,
                                      uint8_t *out_arr, uint16_t *out_layer, uint16_t *out_x, uint16_t *out_y)
{
    uint32_t fi = r2d_atlas_fmt_index(fmt);
    LnvR2dAtlasPool_ *pool = &r->atlases[fi];
    uint32_t a, l;
    uint32_t img_pages = 0u, glyph_pages = 0u, img_limit;
    uint32_t total_pages = r2d_atlas_total_pages(r, fi);
    LnvResult err = LNV_OK;

    r2d_atlas_count_pages(pool, &img_pages, &glyph_pages);
#if defined(LNV_HAS_TEXT)
    /* Always reserve at least 1 layer for glyph pages in both A8 and RGBA8 pools when >= 2 layers exist. */
    img_limit = (total_pages >= 2u) ? (total_pages - 1u) : (glyph_pages > 0u ? 0u : 1u);
#else
    img_limit = total_pages;
#endif

    /* 1. Try existing initialized non-glyph pages first. */
    for (a = 0u; a < pool->array_count; ++a) {
        LnvR2dAtlasArray_ *arr = &pool->arrays[a];
        for (l = 0u; l < arr->layer_count; ++l) {
            if (!arr->pages[l].initialized || arr->pages[l].is_glyph_page) continue;
            if (r2d_page_try_alloc(r, &arr->pages[l], rw, rh, out_x, out_y, &err)) {
                *out_arr = (uint8_t)a;
                *out_layer = (uint16_t)l;
                return LNV_OK;
            }
            if (err != LNV_OK) return err;
        }
    }

    if (img_pages < img_limit) {
        /* 2. Activate an unused layer in an existing array. */
        for (a = 0u; a < pool->array_count; ++a) {
            LnvR2dAtlasArray_ *arr = &pool->arrays[a];
            for (l = 0u; l < arr->layer_count; ++l) {
                LnvR2dAtlasPage_ *p = &arr->pages[l];
                LnvR2dFreeRect_ full;
                if (p->initialized) continue;
                full.x = 0u; full.y = 0u;
                full.w = (uint16_t)r->atlas_page_size;
                full.h = (uint16_t)r->atlas_page_size;
                err = r2d_page_push_free(r, p, full);
                if (err != LNV_OK) return err;
                p->initialized = true;
                pool->layers_used++;
                if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
                    *out_arr = (uint8_t)a;
                    *out_layer = (uint16_t)l;
                    return LNV_OK;
                }
                return err != LNV_OK ? err : LNV_ERR_LIMIT_EXCEEDED;
            }
        }

        /* 3. Lazily create another texture array if allowed by atlas_max_arrays. */
        if (pool->array_count < r->atlas_max_arrays) {
            uint32_t new_a = pool->array_count;
            LnvR2dAtlasPage_ *p;
            LnvR2dFreeRect_ full;
            err = r2d_atlas_create_array(r, fmt, new_a);
            if (err != LNV_OK) return err;
            p = &pool->arrays[new_a].pages[0];
            full.x = 0u; full.y = 0u;
            full.w = (uint16_t)r->atlas_page_size;
            full.h = (uint16_t)r->atlas_page_size;
            err = r2d_page_push_free(r, p, full);
            if (err != LNV_OK) return err;
            p->initialized = true;
            pool->layers_used++;
            if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
                *out_arr = (uint8_t)new_a;
                *out_layer = 0u;
                return LNV_OK;
            }
            return err != LNV_OK ? err : LNV_ERR_LIMIT_EXCEEDED;
        }

#if defined(LNV_HAS_TEXT)
        /* 4. Image fallback (A8 and RGBA8): reclaim one evictable LRU glyph page while keeping >= 1 glyph page. */
        if (glyph_pages > 1u) {
            uint64_t completed = lnv_gpu_completed_frame(r->device);
            uint64_t best_seq = UINT64_MAX;
            uint32_t ev_a = UINT32_MAX, ev_l = UINT32_MAX;
            for (a = 0u; a < pool->array_count; ++a) {
                LnvR2dAtlasArray_ *arr = &pool->arrays[a];
                for (l = 0u; l < arr->layer_count; ++l) {
                    const LnvR2dAtlasPage_ *p = &arr->pages[l];
                    if (!p->initialized || !p->is_glyph_page) continue;
                    if (r->canvas_open && p->last_canvas_seq >= r->pass_seq) continue;
                    if (p->lru_frame > completed) continue;
                    if (p->lru_seq < best_seq) {
                        best_seq = p->lru_seq;
                        ev_a = a;
                        ev_l = l;
                    }
                }
            }
            if (ev_a != UINT32_MAX) {
                LnvR2dAtlasPage_ *p = &pool->arrays[ev_a].pages[ev_l];
                uint32_t page_sz = r->atlas_page_size;
                uint32_t bpp = r2d_image_bpp(fmt);
                LnvR2dFreeRect_ full;
                lnv_r2d_glyph_cache_evict_page_(r, fi, (uint8_t)ev_a, (uint16_t)ev_l);
                if (p->cpu_pixels != NULL) {
                    lnv_free(r->alloc, p->cpu_pixels, (size_t)page_sz * (size_t)page_sz * (size_t)bpp, 16u);
                    p->cpu_pixels = NULL;
                }
                p->is_glyph_page = false;
                p->glyph_gen = 0u;
                p->live_allocs = 0u;
                p->lru_frame = 0u;
                p->lru_seq = 0u;
                p->last_canvas_seq = 0u;
                p->dirty_x0 = page_sz;
                p->dirty_y0 = page_sz;
                p->dirty_x1 = 0u;
                p->dirty_y1 = 0u;
                p->free_count = 0u;
                full.x = 0u; full.y = 0u;
                full.w = (uint16_t)page_sz;
                full.h = (uint16_t)page_sz;
                err = r2d_page_push_free(r, p, full);
                if (err != LNV_OK) return err;
                if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
                    *out_arr = (uint8_t)ev_a;
                    *out_layer = (uint16_t)ev_l;
                    return LNV_OK;
                }
                return err != LNV_OK ? err : LNV_ERR_LIMIT_EXCEEDED;
            }
        }
#endif
    }

    return LNV_ERR_LIMIT_EXCEEDED;
}

/* ---- Glyph atlas pages (A8 & RGBA8) with per-page LRU eviction & batch upload ---------------- */

static LnvResult r2d_page_init_glyph(LnvRender2D *r, LnvR2dAtlasPage_ *p, uint32_t bpp)
{
    uint32_t page_sz = r->atlas_page_size;
    size_t page_bytes = (size_t)page_sz * (size_t)page_sz * (size_t)bpp;
    LnvR2dFreeRect_ full;
    LnvResult err;

    if (p->cpu_pixels == NULL) {
        p->cpu_pixels = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, page_bytes, 16u);
        if (p->cpu_pixels == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    full.x = 0u;
    full.y = 0u;
    full.w = (uint16_t)page_sz;
    full.h = (uint16_t)page_sz;
    p->free_count = 0u;
    err = r2d_page_push_free(r, p, full);
    if (err != LNV_OK) return err;
    p->live_allocs = 0u;
    p->initialized = true;
    p->is_glyph_page = true;
    p->glyph_gen = 1u;
    p->dirty_x0 = page_sz;
    p->dirty_y0 = page_sz;
    p->dirty_x1 = 0u;
    p->dirty_y1 = 0u;
    return LNV_OK;
}

void lnv_r2d_atlas_touch_glyph_page_(LnvRender2D *r, uint32_t fmt_idx, uint8_t arr_idx, uint16_t layer_idx)
{
    LnvR2dAtlasPool_ *pool;
    LnvR2dAtlasPage_ *p;
    if (fmt_idx > 1u) return;
    pool = &r->atlases[fmt_idx];
    if (arr_idx >= pool->array_count || layer_idx >= pool->arrays[arr_idx].layer_count) return;
    p = &pool->arrays[arr_idx].pages[layer_idx];
    p->lru_frame = lnv_gpu_current_frame(r->device);
    p->lru_seq = ++r->glyph_lru_tick;
    p->last_canvas_seq = r->pass_seq;
}

static bool r2d_atlas_claim_new_glyph_page(LnvRender2D *r, LnvR2dAtlasPool_ *pool, uint32_t fmt_idx,
                                           LnvRender2DImageFormat img_fmt, uint32_t bpp, uint16_t rw, uint16_t rh,
                                           uint8_t *out_arr, uint16_t *out_layer, uint16_t *out_x, uint16_t *out_y,
                                           uint32_t *out_gen, LnvResult *out_err)
{
    uint32_t a, l;
    LnvResult err = LNV_OK;

    *out_err = LNV_OK;
    for (a = 0u; a < pool->array_count; ++a) {
        LnvR2dAtlasArray_ *arr = &pool->arrays[a];
        for (l = 0u; l < arr->layer_count; ++l) {
            LnvR2dAtlasPage_ *p = &arr->pages[l];
            if (p->initialized) continue;
            err = r2d_page_init_glyph(r, p, bpp);
            if (err != LNV_OK) { *out_err = err; return false; }
            pool->layers_used++;
            if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
                *out_arr = (uint8_t)a;
                *out_layer = (uint16_t)l;
                *out_gen = p->glyph_gen;
                lnv_r2d_atlas_touch_glyph_page_(r, fmt_idx, (uint8_t)a, (uint16_t)l);
                return true;
            }
            *out_err = err != LNV_OK ? err : LNV_ERR_LIMIT_EXCEEDED;
            return false;
        }
    }

    if (pool->array_count < r->atlas_max_arrays) {
        uint32_t new_a = pool->array_count;
        LnvR2dAtlasPage_ *p;
        err = r2d_atlas_create_array(r, img_fmt, new_a);
        if (err != LNV_OK) { *out_err = err; return false; }
        p = &pool->arrays[new_a].pages[0];
        err = r2d_page_init_glyph(r, p, bpp);
        if (err != LNV_OK) { *out_err = err; return false; }
        pool->layers_used++;
        if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
            *out_arr = (uint8_t)new_a;
            *out_layer = 0u;
            *out_gen = p->glyph_gen;
            lnv_r2d_atlas_touch_glyph_page_(r, fmt_idx, (uint8_t)new_a, 0u);
            return true;
        }
        *out_err = err != LNV_OK ? err : LNV_ERR_LIMIT_EXCEEDED;
        return false;
    }

    return false;
}

LnvResult lnv_r2d_atlas_alloc_glyph_slot_(LnvRender2D *r, uint32_t fmt_idx, uint16_t rw, uint16_t rh,
                                          uint8_t *out_arr, uint16_t *out_layer,
                                          uint16_t *out_x, uint16_t *out_y, uint32_t *out_gen,
                                          bool *out_evicted, uint8_t *out_ev_arr, uint16_t *out_ev_layer)
{
    LnvR2dAtlasPool_ *pool;
    LnvRender2DImageFormat img_fmt;
    uint32_t bpp;
    uint32_t a, l, img_pages = 0u, glyph_pages = 0u;
    uint32_t glyph_limit;
    LnvResult err = LNV_OK;

    *out_evicted = false;
    *out_ev_arr = 0u;
    *out_ev_layer = 0u;

    if (fmt_idx > 1u) return LNV_ERR_INVALID_ARGUMENT;
    if (rw > r->atlas_page_size || rh > r->atlas_page_size) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    pool = &r->atlases[fmt_idx];
    img_fmt = (fmt_idx == LNV_R2D_ATLAS_FMT_A8) ? LNV_RENDER2D_IMAGE_A8 : LNV_RENDER2D_IMAGE_RGBA8;
    bpp = (fmt_idx == LNV_R2D_ATLAS_FMT_A8) ? 1u : 4u;
    glyph_limit = r2d_atlas_glyph_page_limit(r, fmt_idx);

    r2d_atlas_count_pages(pool, &img_pages, &glyph_pages);

    /* 1. Try existing initialized glyph pages first. */
    for (a = 0u; a < pool->array_count; ++a) {
        LnvR2dAtlasArray_ *arr = &pool->arrays[a];
        for (l = 0u; l < arr->layer_count; ++l) {
            LnvR2dAtlasPage_ *p = &arr->pages[l];
            if (!p->initialized || !p->is_glyph_page) continue;
            if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
                *out_arr = (uint8_t)a;
                *out_layer = (uint16_t)l;
                *out_gen = p->glyph_gen;
                lnv_r2d_atlas_touch_glyph_page_(r, fmt_idx, (uint8_t)a, (uint16_t)l);
                return LNV_OK;
            }
            if (err != LNV_OK) return err;
        }
    }

    /* 2 & 3. Under the soft glyph page quota (half of pool pages, min 1), claim an unused layer or new array. */
    if (glyph_pages < glyph_limit) {
        if (r2d_atlas_claim_new_glyph_page(r, pool, fmt_idx, img_fmt, bpp, rw, rh,
                                           out_arr, out_layer, out_x, out_y, out_gen, &err)) {
            return LNV_OK;
        }
        if (err != LNV_OK) return err;
    }

    /* 4. Per-page LRU eviction among existing glyph pages (RFC-0007 §8, RFC-0009 GPU-safe retirement). */
    {
        uint64_t completed = lnv_gpu_completed_frame(r->device);
        uint64_t best_seq = UINT64_MAX;
        uint32_t ev_a = UINT32_MAX, ev_l = UINT32_MAX;
        for (a = 0u; a < pool->array_count; ++a) {
            LnvR2dAtlasArray_ *arr = &pool->arrays[a];
            for (l = 0u; l < arr->layer_count; ++l) {
                const LnvR2dAtlasPage_ *p = &arr->pages[l];
                if (!p->initialized || !p->is_glyph_page) continue;
                if (p->last_canvas_seq >= r->pass_seq) continue;
                if (p->lru_frame > completed) continue;
                if (p->lru_seq < best_seq) {
                    best_seq = p->lru_seq;
                    ev_a = a;
                    ev_l = l;
                }
            }
        }
        if (ev_a != UINT32_MAX) {
            LnvR2dAtlasPage_ *p = &pool->arrays[ev_a].pages[ev_l];
            uint32_t page_sz = r->atlas_page_size;
            p->glyph_gen++;
            if (p->glyph_gen == 0u) p->glyph_gen = 1u;
            p->live_allocs = 0u;
            p->free_count = 1u;
            p->free_rects[0].x = 0u;
            p->free_rects[0].y = 0u;
            p->free_rects[0].w = (uint16_t)page_sz;
            p->free_rects[0].h = (uint16_t)page_sz;
            p->dirty_x0 = page_sz;
            p->dirty_y0 = page_sz;
            p->dirty_x1 = 0u;
            p->dirty_y1 = 0u;
            *out_evicted = true;
            *out_ev_arr = (uint8_t)ev_a;
            *out_ev_layer = (uint16_t)ev_l;
            if (r2d_page_try_alloc(r, p, rw, rh, out_x, out_y, &err)) {
                *out_arr = (uint8_t)ev_a;
                *out_layer = (uint16_t)ev_l;
                *out_gen = p->glyph_gen;
                lnv_r2d_atlas_touch_glyph_page_(r, fmt_idx, (uint8_t)ev_a, (uint16_t)ev_l);
                return LNV_OK;
            }
            return err != LNV_OK ? err : LNV_ERR_LIMIT_EXCEEDED;
        }
    }

    /* 5. Soft-quota overflow: all existing glyph pages are pinned in the current frame / in-flight GPU frames.
     *    If unused layers or array capacity remain, expand past the soft quota; user images can reclaim
     *    these pages via r2d_atlas_alloc_slot step 4 once their frames complete. */
    if (glyph_pages >= glyph_limit) {
        if (r2d_atlas_claim_new_glyph_page(r, pool, fmt_idx, img_fmt, bpp, rw, rh,
                                           out_arr, out_layer, out_x, out_y, out_gen, &err)) {
            return LNV_OK;
        }
        if (err != LNV_OK) return err;
    }

    /* Text comes before shapes, which have a layer to themselves (kept.c). */
    if (fmt_idx == LNV_R2D_ATLAS_FMT_A8 && r->kept != NULL) r->kept->give_up = r->kept->has_page;
    return LNV_ERR_LIMIT_EXCEEDED;
}

void lnv_r2d_atlas_write_glyph_pixels_(LnvRender2D *r, uint32_t fmt_idx, uint8_t arr_idx, uint16_t layer_idx,
                                       uint16_t slot_x, uint16_t slot_y,
                                       uint32_t glyph_w, uint32_t glyph_h,
                                       const uint8_t *pixels, uint32_t pitch)
{
    LnvR2dAtlasPool_ *pool;
    LnvR2dAtlasPage_ *p;
    uint32_t page_sz = r->atlas_page_size;
    uint32_t bpp = (fmt_idx == LNV_R2D_ATLAS_FMT_A8) ? 1u : 4u;
    uint32_t rw = glyph_w + 2u;
    uint32_t rh = glyph_h + 2u;
    size_t page_pitch = (size_t)page_sz * (size_t)bpp;
    uint32_t row;

    if (fmt_idx > 1u) return;
    pool = &r->atlases[fmt_idx];
    if (arr_idx >= pool->array_count || layer_idx >= pool->arrays[arr_idx].layer_count) return;
    p = &pool->arrays[arr_idx].pages[layer_idx];
    if (p->cpu_pixels == NULL) return;

    /* Clear 1-px transparent top and bottom border rows. */
    memset(p->cpu_pixels + (size_t)slot_y * page_pitch + (size_t)slot_x * bpp, 0, (size_t)rw * bpp);
    memset(p->cpu_pixels + (size_t)(slot_y + glyph_h + 1u) * page_pitch + (size_t)slot_x * bpp, 0, (size_t)rw * bpp);

    /* Copy glyph interior rows with 1-px transparent left and right border pixels. */
    for (row = 0u; row < glyph_h; ++row) {
        uint8_t *dst = p->cpu_pixels + (size_t)(slot_y + 1u + row) * page_pitch + (size_t)slot_x * bpp;
        memset(dst, 0, bpp);
        if (pixels != NULL && glyph_w > 0u) {
            memcpy(dst + bpp, pixels + (size_t)row * pitch, (size_t)glyph_w * bpp);
        } else if (glyph_w > 0u) {
            memset(dst + bpp, 0, (size_t)glyph_w * bpp);
        }
        memset(dst + (size_t)(glyph_w + 1u) * bpp, 0, bpp);
    }

    if ((uint32_t)slot_x < p->dirty_x0) p->dirty_x0 = (uint32_t)slot_x;
    if ((uint32_t)slot_y < p->dirty_y0) p->dirty_y0 = (uint32_t)slot_y;
    if ((uint32_t)slot_x + rw > p->dirty_x1) p->dirty_x1 = (uint32_t)slot_x + rw;
    if ((uint32_t)slot_y + rh > p->dirty_y1) p->dirty_y1 = (uint32_t)slot_y + rh;
}

LnvResult lnv_r2d_atlas_flush_glyph_pages_(LnvRender2D *r, uint64_t *out_upload_bytes)
{
    uint32_t page_sz = r->atlas_page_size;
    uint32_t fi, a, l;
    uint64_t total = 0u;

    for (fi = 0u; fi < 2u; ++fi) {
        LnvR2dAtlasPool_ *pool = &r->atlases[fi];
        uint32_t bpp = (fi == LNV_R2D_ATLAS_FMT_A8) ? 1u : 4u;
        uint32_t page_pitch = page_sz * bpp;
        for (a = 0u; a < pool->array_count; ++a) {
            LnvR2dAtlasArray_ *arr = &pool->arrays[a];
            for (l = 0u; l < arr->layer_count; ++l) {
                LnvR2dAtlasPage_ *p = &arr->pages[l];
                if (!p->initialized || !p->is_glyph_page || p->cpu_pixels == NULL) continue;
                if (p->dirty_x0 < p->dirty_x1 && p->dirty_y0 < p->dirty_y1) {
                    LnvGpuTextureRegion reg;
                    const uint8_t *src = p->cpu_pixels + (size_t)p->dirty_y0 * page_pitch + (size_t)p->dirty_x0 * bpp;
                    LnvResult res;
                    memset(&reg, 0, sizeof(reg));
                    reg.x = p->dirty_x0;
                    reg.y = p->dirty_y0;
                    reg.width = p->dirty_x1 - p->dirty_x0;
                    reg.height = p->dirty_y1 - p->dirty_y0;
                    reg.layer = l;
                    res = lnv_gpu_texture_update(r->device, arr->tex, &reg, src, page_pitch);
                    if (res != LNV_OK) return res;
                    total += (uint64_t)reg.width * (uint64_t)reg.height * (uint64_t)bpp;
                    p->dirty_x0 = page_sz;
                    p->dirty_y0 = page_sz;
                    p->dirty_x1 = 0u;
                    p->dirty_y1 = 0u;
                }
            }
        }
    }
    if (out_upload_bytes != NULL) *out_upload_bytes += total;
    return LNV_OK;
}

/* ---- Deferred upload queue & GPU-safe retirement --------------------------------------------- */

static void r2d_free_upload_node(LnvRender2D *r, LnvR2dPendingUpload_ *u)
{
    if (u->pixels != NULL) {
        lnv_free(r->alloc, u->pixels, u->byte_size, 16u);
        u->pixels = NULL;
    }
}

static LnvResult r2d_enqueue_upload(LnvRender2D *r, const LnvR2dPendingUpload_ *u)
{
    if (r->pending_upload_count == r->pending_upload_cap) {
        uint32_t new_cap = r->pending_upload_cap == 0u ? 16u : r->pending_upload_cap * 2u;
        size_t bytes = 0;
        LnvR2dPendingUpload_ *grown;
        if (new_cap < r->pending_upload_cap ||
            lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dPendingUpload_), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        grown = (LnvR2dPendingUpload_ *)lnv_realloc(r->alloc, r->pending_uploads,
                                                    (size_t)r->pending_upload_cap * sizeof(LnvR2dPendingUpload_),
                                                    bytes, LNV_R2D_ALIGNOF(LnvR2dPendingUpload_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->pending_uploads = grown;
        r->pending_upload_cap = new_cap;
    }
    r->pending_uploads[r->pending_upload_count++] = *u;
    return LNV_OK;
}

static void r2d_cancel_uploads_for_image(LnvRender2D *r, uint64_t image_id)
{
    uint32_t i = 0u;
    while (i < r->pending_upload_count) {
        if (r->pending_uploads[i].image_id == image_id) {
            r2d_free_upload_node(r, &r->pending_uploads[i]);
            if (i + 1u < r->pending_upload_count) {
                memmove(&r->pending_uploads[i], &r->pending_uploads[i + 1u],
                        (size_t)(r->pending_upload_count - i - 1u) * sizeof(LnvR2dPendingUpload_));
            }
            r->pending_upload_count--;
        } else {
            ++i;
        }
    }
}

static LnvResult r2d_enqueue_free(LnvRender2D *r, const LnvR2dPendingFree_ *pf)
{
    if (r->pending_free_count == r->pending_free_cap) {
        uint32_t new_cap = r->pending_free_cap == 0u ? 16u : r->pending_free_cap * 2u;
        size_t bytes = 0;
        LnvR2dPendingFree_ *grown;
        if (new_cap < r->pending_free_cap ||
            lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dPendingFree_), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        grown = (LnvR2dPendingFree_ *)lnv_realloc(r->alloc, r->pending_frees,
                                                  (size_t)r->pending_free_cap * sizeof(LnvR2dPendingFree_),
                                                  bytes, LNV_R2D_ALIGNOF(LnvR2dPendingFree_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->pending_frees = grown;
        r->pending_free_cap = new_cap;
    }
    r->pending_frees[r->pending_free_count++] = *pf;
    return LNV_OK;
}

static LnvResult r2d_enqueue_dedicated_destroy(LnvRender2D *r, LnvGpuTexture tex)
{
    if (r->pending_dedicated_destroy_count == r->pending_dedicated_destroy_cap) {
        uint32_t new_cap = r->pending_dedicated_destroy_cap == 0u ? 8u : r->pending_dedicated_destroy_cap * 2u;
        size_t bytes = 0;
        LnvGpuTexture *grown;
        if (new_cap < r->pending_dedicated_destroy_cap ||
            lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvGpuTexture), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        grown = (LnvGpuTexture *)lnv_realloc(r->alloc, r->pending_dedicated_destroys,
                                             (size_t)r->pending_dedicated_destroy_cap * sizeof(LnvGpuTexture),
                                             bytes, LNV_R2D_ALIGNOF(LnvGpuTexture));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->pending_dedicated_destroys = grown;
        r->pending_dedicated_destroy_cap = new_cap;
    }
    r->pending_dedicated_destroys[r->pending_dedicated_destroy_count++] = tex;
    return LNV_OK;
}

void lnv_r2d_atlas_flush_dedicated_destroys_(LnvRender2D *r)
{
    uint32_t i;
    for (i = 0u; i < r->pending_dedicated_destroy_count; ++i) {
        if (r->pending_dedicated_destroys[i].id != 0u) {
            lnv_gpu_texture_destroy(r->device, r->pending_dedicated_destroys[i]);
        }
    }
    r->pending_dedicated_destroy_count = 0u;
}

void lnv_r2d_atlas_reclaim_retired_(LnvRender2D *r)
{
    uint64_t completed = lnv_gpu_completed_frame(r->device);
    uint32_t i = 0u, fi, a, l;
    while (i < r->pending_free_count) {
        const LnvR2dPendingFree_ *pf = &r->pending_frees[i];
        if (completed >= pf->used_frame) {
            uint32_t pfi = r2d_atlas_fmt_index(pf->format);
            LnvR2dAtlasPage_ *p = &r->atlases[pfi].arrays[pf->array_idx].pages[pf->layer_idx];
            r2d_page_free_rect(r, p, pf->x, pf->y, pf->w, pf->h);
            r->pending_frees[i] = r->pending_frees[--r->pending_free_count];
        } else {
            ++i;
        }
    }
    /* Reclaim pages whose only remaining live_allocs were in-flight frees that hit OOM (28#33). */
    for (fi = 0u; fi < 2u; ++fi) {
        LnvR2dAtlasPool_ *pool = &r->atlases[fi];
        for (a = 0u; a < pool->array_count; ++a) {
            LnvR2dAtlasArray_ *arr = &pool->arrays[a];
            for (l = 0u; l < arr->layer_count; ++l) {
                LnvR2dAtlasPage_ *p = &arr->pages[l];
                if (p->orphaned_allocs > 0u && p->live_allocs <= p->orphaned_allocs &&
                    completed >= p->orphaned_frame) {
                    p->live_allocs = 0u;
                    p->orphaned_allocs = 0u;
                    p->orphaned_frame = 0u;
                    if (p->initialized) {
                        p->free_count = 1u;
                        p->free_rects[0].x = 0u;
                        p->free_rects[0].y = 0u;
                        p->free_rects[0].w = (uint16_t)r->atlas_page_size;
                        p->free_rects[0].h = (uint16_t)r->atlas_page_size;
                    }
                }
            }
        }
    }
}

/* ---- Pixel staging (straight->premul RGBA8 + 1-px edge border replication) ------------------- */

static float r2d_from_half_(uint32_t h)   /* finite; without its sign */
{
    const uint32_t u = (h & 0x7FFFu) << 13;
    float v;
    memcpy(&v, &u, sizeof(v));
    return v * 5.192296858534828e33f;   /* 2^112, the difference of the exponents */
}

static uint32_t r2d_to_half_(float v)     /* 0..65504, cut off to the next below */
{
    uint32_t u;
    v *= 1.925929944387236e-34f;   /* 2^-112 */
    memcpy(&u, &v, sizeof(u));
    return u >> 13;
}

/* Half floats, straight to premultiplied. What is not a number is 0, what is infinite the largest number, and alpha is 0..1. */
static void r2d_copy_row_half_(uint8_t *dst, const uint8_t *src, uint32_t width)
{
    uint32_t x, k;
    for (x = 0u; x < width; ++x) {
        uint16_t p[4];
        float a;
        memcpy(p, src + (size_t)x * 8u, sizeof(p));
        for (k = 0u; k < 4u; ++k) {
            if ((p[k] & 0x7C00u) == 0x7C00u) p[k] = (uint16_t)((p[k] & 0x03FFu) != 0u ? 0u : (p[k] & 0x8000u) | 0x7BFFu);
        }
        if ((p[3] & 0x8000u) != 0u) p[3] = 0u;
        if (p[3] < 0x3C00u) {
            a = r2d_from_half_(p[3]);
            for (k = 0u; k < 3u; ++k) p[k] = (uint16_t)((p[k] & 0x8000u) | r2d_to_half_(r2d_from_half_(p[k]) * a));
        } else {
            p[3] = 0x3C00u;
        }
        memcpy(dst + (size_t)x * 8u, p, sizeof(p));
    }
}

static void r2d_copy_row_converted(uint8_t *dst, const uint8_t *src, uint32_t width, LnvRender2DImageFormat fmt)
{
    if (src == NULL) {
        memset(dst, 0, (size_t)width * r2d_image_bpp(fmt));
        return;
    }
    if (fmt == LNV_RENDER2D_IMAGE_A8) {
        memcpy(dst, src, width);
    } else if (fmt == LNV_RENDER2D_IMAGE_RGBA16F) {
        r2d_copy_row_half_(dst, src, width);
    } else {
        uint32_t x;
        for (x = 0u; x < width; ++x) {
            uint32_t a = src[x * 4u + 3u];
            dst[x * 4u + 0u] = (uint8_t)((src[x * 4u + 0u] * a + 127u) / 255u);
            dst[x * 4u + 1u] = (uint8_t)((src[x * 4u + 1u] * a + 127u) / 255u);
            dst[x * 4u + 2u] = (uint8_t)((src[x * 4u + 2u] * a + 127u) / 255u);
            dst[x * 4u + 3u] = (uint8_t)a;
        }
    }
}

static LnvResult r2d_stage_image_upload(LnvRender2D *r, uint64_t image_id, const LnvR2dImageRec_ *rec,
                                        uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                        const void *pixels, uint32_t row_pitch)
{
    uint32_t bpp = r2d_image_bpp(rec->format);
    uint32_t pad_l = 0u, pad_r = 0u, pad_t = 0u, pad_b = 0u;
    uint32_t total_w, total_h, dst_pitch;
    size_t byte_size = 0;
    uint8_t *buf;
    uint32_t row;
    LnvR2dPendingUpload_ u;
    LnvResult res;

    if (!rec->dedicated) {
        if (x == 0u) pad_l = 1u;
        if (x + w == rec->width) pad_r = 1u;
        if (y == 0u) pad_t = 1u;
        if (y + h == rec->height) pad_b = 1u;
    }
    total_w = w + pad_l + pad_r;
    total_h = h + pad_t + pad_b;
    dst_pitch = total_w * bpp;
    if (lnv_mul_overflow_size((size_t)dst_pitch, (size_t)total_h, &byte_size)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    buf = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, byte_size, 16u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    /* Copy interior rows with straight->premul conversion for RGBA8. */
    for (row = 0u; row < h; ++row) {
        const uint8_t *src_row = pixels != NULL ? ((const uint8_t *)pixels + (size_t)row * row_pitch) : NULL;
        uint8_t *dst_row = buf + (size_t)(row + pad_t) * dst_pitch + (size_t)pad_l * bpp;
        r2d_copy_row_converted(dst_row, src_row, w, rec->format);
    }

    /* Replicate 1-px edge border (and corners) for atlas images to prevent bilinear bleed. */
    if (!rec->dedicated) {
        if (pad_t != 0u) {
            memcpy(buf + (size_t)pad_l * bpp,
                   buf + (size_t)pad_t * dst_pitch + (size_t)pad_l * bpp,
                   (size_t)w * bpp);
        }
        if (pad_b != 0u) {
            memcpy(buf + (size_t)(pad_t + h) * dst_pitch + (size_t)pad_l * bpp,
                   buf + (size_t)(pad_t + h - 1u) * dst_pitch + (size_t)pad_l * bpp,
                   (size_t)w * bpp);
        }
        for (row = 0u; row < total_h; ++row) {
            uint8_t *rptr = buf + (size_t)row * dst_pitch;
            if (pad_l != 0u) {
                memcpy(rptr, rptr + bpp, bpp);
            }
            if (pad_r != 0u) {
                memcpy(rptr + (size_t)(pad_l + w) * bpp,
                       rptr + (size_t)(pad_l + w - 1u) * bpp, bpp);
            }
        }
    }

    memset(&u, 0, sizeof(u));
    u.image_id = image_id;
    u.queued_gen = lnv_gpu_device_generation(r->device);
    if (rec->dedicated) {
        u.tex = rec->dedicated_tex;
        u.layer = 0u;
        u.dst_x = x;
        u.dst_y = y;
    } else {
        uint32_t fi = r2d_atlas_fmt_index(rec->format);
        u.tex = r->atlases[fi].arrays[rec->array_idx].tex;
        u.layer = rec->layer_idx;
        u.dst_x = (uint32_t)rec->atlas_x + 1u + x - pad_l;
        u.dst_y = (uint32_t)rec->atlas_y + 1u + y - pad_t;
    }
    u.width = total_w;
    u.height = total_h;
    u.row_pitch = dst_pitch;
    u.pixels = buf;
    u.byte_size = byte_size;

    res = r2d_enqueue_upload(r, &u);
    if (res != LNV_OK) {
        lnv_free(r->alloc, buf, byte_size, 16u);
        return res;
    }
    return LNV_OK;
}

/* ---- Module hooks ---------------------------------------------------------------------------- */

LnvResult lnv_r2d_atlas_init_(LnvRender2D *r)
{
    LnvResult res = lnv_handle_table_init(&r->images, r->alloc, sizeof(LnvR2dImageRec_),
                                          LNV_R2D_ALIGNOF(LnvR2dImageRec_),
                                          LNV_HANDLE_TAG_RENDER2D_IMAGE, LNV_R2D_MAX_IMAGES);
    if (res == LNV_OK) r->images_init = true;
    return res;
}

void lnv_r2d_atlas_destroy_(LnvRender2D *r)
{
    uint32_t i, fi, a, l;

    for (i = 0u; i < r->pending_upload_count; ++i) {
        r2d_free_upload_node(r, &r->pending_uploads[i]);
    }
    if (r->pending_uploads != NULL) {
        lnv_free(r->alloc, r->pending_uploads,
                 (size_t)r->pending_upload_cap * sizeof(LnvR2dPendingUpload_),
                 LNV_R2D_ALIGNOF(LnvR2dPendingUpload_));
        r->pending_uploads = NULL;
    }
    lnv_r2d_atlas_flush_dedicated_destroys_(r);
    if (r->pending_dedicated_destroys != NULL) {
        lnv_free(r->alloc, r->pending_dedicated_destroys,
                 (size_t)r->pending_dedicated_destroy_cap * sizeof(LnvGpuTexture),
                 LNV_R2D_ALIGNOF(LnvGpuTexture));
        r->pending_dedicated_destroys = NULL;
    }
    if (r->pending_frees != NULL) {
        lnv_free(r->alloc, r->pending_frees,
                 (size_t)r->pending_free_cap * sizeof(LnvR2dPendingFree_),
                 LNV_R2D_ALIGNOF(LnvR2dPendingFree_));
        r->pending_frees = NULL;
    }

    if (r->images_init) {
        uint32_t cursor = 0u;
        uint64_t h = 0u;
        void *payload = NULL;
        while (lnv_handle_table_next(&r->images, &cursor, &h, &payload)) {
            LnvR2dImageRec_ *rec = (LnvR2dImageRec_ *)payload;
            if (rec->dedicated && rec->dedicated_tex.id != 0u) {
                lnv_gpu_texture_destroy(r->device, rec->dedicated_tex);
            }
            if (rec->drawing != NULL) rec->drawing->ops->release(rec->drawing);
        }
        lnv_handle_table_destroy(&r->images);
        r->images_init = false;
    }

    for (fi = 0u; fi < 2u; ++fi) {
        LnvR2dAtlasPool_ *pool = &r->atlases[fi];
        uint32_t bpp = (fi == LNV_R2D_ATLAS_FMT_A8) ? 1u : 4u;
        for (a = 0u; a < pool->array_count; ++a) {
            LnvR2dAtlasArray_ *arr = &pool->arrays[a];
            if (arr->tex.id != 0u) {
                lnv_gpu_texture_destroy(r->device, arr->tex);
            }
            if (arr->pages != NULL) {
                uint32_t page_sz = r->atlas_page_size;
                for (l = 0u; l < arr->layer_count; ++l) {
                    if (arr->pages[l].free_rects != NULL) {
                        lnv_free(r->alloc, arr->pages[l].free_rects,
                                 (size_t)arr->pages[l].free_cap * sizeof(LnvR2dFreeRect_),
                                 LNV_R2D_ALIGNOF(LnvR2dFreeRect_));
                    }
                    if (arr->pages[l].cpu_pixels != NULL) {
                        lnv_free(r->alloc, arr->pages[l].cpu_pixels,
                                 (size_t)page_sz * (size_t)page_sz * (size_t)bpp, 16u);
                    }
                }
                lnv_free(r->alloc, arr->pages, (size_t)arr->layer_count * sizeof(LnvR2dAtlasPage_),
                         LNV_R2D_ALIGNOF(LnvR2dAtlasPage_));
            }
        }
    }
}

LnvResult lnv_r2d_atlas_on_recovery_(LnvRender2D *r, uint64_t new_gen)
{
    uint32_t fi, a, l, i;
    uint32_t page_sz = r->atlas_page_size;
    LnvResult res = LNV_OK;

    /* Discard stale pre-loss pending uploads; keep any queued after recovery. */
    i = 0u;
    while (i < r->pending_upload_count) {
        if (r->pending_uploads[i].queued_gen < new_gen) {
            r2d_free_upload_node(r, &r->pending_uploads[i]);
            if (i + 1u < r->pending_upload_count) {
                memmove(&r->pending_uploads[i], &r->pending_uploads[i + 1u],
                        (size_t)(r->pending_upload_count - i - 1u) * sizeof(LnvR2dPendingUpload_));
            }
            r->pending_upload_count--;
        } else {
            ++i;
        }
    }

    /* Clear all created atlas pages to transparent zeros (RFC-0007 §5). */
    for (fi = 0u; fi < 2u; ++fi) {
        LnvR2dAtlasPool_ *pool = &r->atlases[fi];
        uint32_t bpp = (fi == LNV_R2D_ATLAS_FMT_A8) ? 1u : 4u;
        size_t page_bytes;
        uint8_t *zero_page;
        if (pool->array_count == 0u) continue;
        page_bytes = (size_t)page_sz * (size_t)page_sz * (size_t)bpp;
        zero_page = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, page_bytes, 16u);
        if (zero_page == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (a = 0u; a < pool->array_count && res == LNV_OK; ++a) {
            LnvR2dAtlasArray_ *arr = &pool->arrays[a];
            for (l = 0u; l < arr->layer_count && res == LNV_OK; ++l) {
                LnvGpuTextureRegion reg;
                memset(&reg, 0, sizeof(reg));
                reg.width = page_sz;
                reg.height = page_sz;
                reg.layer = l;
                res = lnv_gpu_texture_update(r->device, arr->tex, &reg, zero_page, page_sz * bpp);
                if (arr->pages[l].initialized && arr->pages[l].is_glyph_page) {
                    LnvR2dAtlasPage_ *gp = &arr->pages[l];
                    gp->glyph_gen++;
                    if (gp->glyph_gen == 0u) gp->glyph_gen = 1u;
                    gp->live_allocs = 0u;
                    gp->free_count = 1u;
                    gp->free_rects[0].x = 0u;
                    gp->free_rects[0].y = 0u;
                    gp->free_rects[0].w = (uint16_t)page_sz;
                    gp->free_rects[0].h = (uint16_t)page_sz;
                    gp->lru_frame = 0u;
                    gp->lru_seq = 0u;
                    gp->last_canvas_seq = 0u;
                    gp->dirty_x0 = page_sz;
                    gp->dirty_y0 = page_sz;
                    gp->dirty_x1 = 0u;
                    gp->dirty_y1 = 0u;
                    if (gp->cpu_pixels != NULL) {
                        memset(gp->cpu_pixels, 0, page_bytes);
                    }
                }
            }
        }
        lnv_free(r->alloc, zero_page, page_bytes, 16u);
        if (res != LNV_OK) return res;
    }

    /* Clear all live dedicated image textures to transparent zeros until owner re-uploads. */
    if (r->images_init) {
        uint32_t cursor = 0u;
        uint64_t h = 0u;
        void *payload = NULL;
        while (lnv_handle_table_next(&r->images, &cursor, &h, &payload)) {
            LnvR2dImageRec_ *rec = (LnvR2dImageRec_ *)payload;
            if (rec->dedicated && rec->dedicated_tex.id != 0u) {
                uint32_t bpp = r2d_image_bpp(rec->format);
                size_t bytes = (size_t)rec->width * (size_t)rec->height * (size_t)bpp;
                uint8_t *zeros = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, bytes, 16u);
                LnvGpuTextureRegion reg;
                if (zeros == NULL) return LNV_ERR_OUT_OF_MEMORY;
                memset(&reg, 0, sizeof(reg));
                reg.width = rec->width;
                reg.height = rec->height;
                res = lnv_gpu_texture_update(r->device, rec->dedicated_tex, &reg, zeros, rec->width * bpp);
                lnv_free(r->alloc, zeros, bytes, 16u);
                if (res != LNV_OK) return res;
            }
        }
    }

    return LNV_OK;
}

bool lnv_r2d_atlas_take_page_(LnvRender2D *r, uint8_t *out_arr, uint16_t *out_layer)
{
    LnvR2dAtlasPool_ *pool = &r->atlases[LNV_R2D_ATLAS_FMT_A8];
    uint32_t a, l;
    if (r2d_atlas_total_pages(r, LNV_R2D_ATLAS_FMT_A8) < 4u) return false;   /* text and pictures need them */
    for (a = 0u; a < r->atlas_max_arrays; ++a) {
        if (a == pool->array_count && r2d_atlas_create_array(r, LNV_RENDER2D_IMAGE_A8, a) != LNV_OK) return false;
        for (l = 0u; l < pool->arrays[a].layer_count; ++l) {
            LnvR2dAtlasPage_ *p = &pool->arrays[a].pages[l];
            if (p->initialized) continue;
            p->initialized = true;   /* like a page of pictures that has no space left */
            p->free_count = 0u;
            p->live_allocs = 1u;
            pool->layers_used++;
            *out_arr = (uint8_t)a;
            *out_layer = (uint16_t)l;
            return true;
        }
    }
    return false;
}

void lnv_r2d_atlas_give_page_(LnvRender2D *r, uint8_t arr, uint16_t layer)
{
    LnvR2dAtlasPool_ *pool = &r->atlases[LNV_R2D_ATLAS_FMT_A8];
    pool->arrays[arr].pages[layer].initialized = false;
    pool->arrays[arr].pages[layer].live_allocs = 0u;
    pool->layers_used--;
}

LnvResult lnv_r2d_atlas_send_shape_(LnvRender2D *r, uint8_t arr, uint16_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *pixels, size_t bytes)
{
    LnvR2dPendingUpload_ u;
    LnvResult res;
    memset(&u, 0, sizeof(u));
    u.queued_gen = r->device_gen;
    u.tex = r->atlases[LNV_R2D_ATLAS_FMT_A8].arrays[arr].tex;
    u.layer = layer;
    u.dst_x = x;
    u.dst_y = y;
    u.width = w;
    u.height = h;
    u.row_pitch = w;
    u.pixels = pixels;
    u.byte_size = bytes;
    res = r2d_enqueue_upload(r, &u);
    if (res != LNV_OK) lnv_free(r->alloc, pixels, bytes, 16u);
    return res;
}

LnvResult lnv_r2d_atlas_flush_uploads_(LnvRender2D *r, bool shapes, uint64_t *out_upload_bytes)
{
    uint32_t i, left = 0u;
    uint64_t total = 0u;
    LnvResult res = LNV_OK;

    for (i = 0u; i < r->pending_upload_count; ++i) {
        LnvR2dPendingUpload_ *u = &r->pending_uploads[i];
        LnvGpuTextureRegion reg;
        LnvResult one;
        if (shapes && u->image_id != 0u) {
            r->pending_uploads[left++] = *u;
            continue;
        }
        memset(&reg, 0, sizeof(reg));
        reg.x = u->dst_x;
        reg.y = u->dst_y;
        reg.width = u->width;
        reg.height = u->height;
        reg.layer = u->layer;
        one = lnv_gpu_texture_update(r->device, u->tex, &reg, u->pixels, u->row_pitch);
        if (one == LNV_ERR_OUT_OF_MEMORY) {   /* nobody has these pixels but us: the next frame sends them, and the rest (KI-2249) */
            res = one;
            break;
        }
        if (one == LNV_OK) total += (uint64_t)u->byte_size;
        else if (res == LNV_OK) res = one;
        r2d_free_upload_node(r, u);
    }
    if (i != left && i != r->pending_upload_count) {
        memmove(r->pending_uploads + left, r->pending_uploads + i, (size_t)(r->pending_upload_count - i) * sizeof(r->pending_uploads[0]));
    }
    r->pending_upload_count -= i - left;
    if (out_upload_bytes != NULL) *out_upload_bytes += total;
    return res;
}

LnvR2dImageRec_ *lnv_r2d_image_get_(LnvRender2D *r, LnvRender2DImage image)
{
    if (r == NULL || !r->images_init || image.id == 0u) return NULL;
    return (LnvR2dImageRec_ *)lnv_handle_table_get(&r->images, image.id);
}

/* ---- Public image API (RFC-0007 §5) ---------------------------------------------------------- */

LnvResult lnv_render2d_image_create(LnvRender2D *r, const LnvRender2DImageDesc *desc, LnvRender2DImage *out_image)
{
    LnvRender2DImageDesc d;
    uint32_t bpp, pitch, max_dim;
    size_t min_pitch_sz = 0;
    bool dedicated;
    uint64_t handle_id = 0u;
    void *payload = NULL;
    LnvR2dImageRec_ *rec;
    LnvResult res;

    if (out_image != NULL) out_image->id = 0u;
    if (r == NULL || desc == NULL || out_image == NULL) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create: NULL argument");
    }
    if (lnv_gpu_device_is_lost(r->device)) {
        return lnv_r2d_fail_(r, LNV_ERR_DEVICE_LOST, "lnv_render2d_image_create: GPU device is lost");
    }
    if (!LNV_DESC_HAS(desc, LnvRender2DImageDesc, debug_name)) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create: desc->size %u is too small",
                             (unsigned)desc->size);
    }
    d = *desc;

    if (d.format > LNV_RENDER2D_IMAGE_RGBA16F) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create: unknown format %u",
                             (unsigned)d.format);
    }
    if ((d.flags & ~(uint32_t)LNV_RENDER2D_IMAGE_DEDICATED) != 0u) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create: unknown flags 0x%x",
                             (unsigned)d.flags);
    }
    max_dim = r->caps.max_texture_2d;
    if (max_dim > LNV_GPU_TEXTURE_SIZE_LIMIT) max_dim = LNV_GPU_TEXTURE_SIZE_LIMIT;
    if (d.width == 0u || d.height == 0u || d.width > max_dim || d.height > max_dim) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_image_create: dimensions %ux%u out of 1..%u",
                             (unsigned)d.width, (unsigned)d.height, (unsigned)max_dim);
    }
    bpp = r2d_image_bpp(d.format);
    if (lnv_mul_overflow_size((size_t)d.width, (size_t)bpp, &min_pitch_sz) || min_pitch_sz > UINT32_MAX) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create: row pitch overflow");
    }
    pitch = d.row_pitch == 0u ? (uint32_t)min_pitch_sz : d.row_pitch;
    if (d.pixels != NULL && pitch < (uint32_t)min_pitch_sz) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create: row_pitch %u < %u",
                             (unsigned)pitch, (unsigned)min_pitch_sz);
    }

    res = lnv_handle_table_create(&r->images, &handle_id, &payload);
    if (res != LNV_OK) return res;
    rec = (LnvR2dImageRec_ *)payload;
    rec->width = d.width;
    rec->height = d.height;
    rec->format = d.format;
    if (d.debug_name != NULL) {
        snprintf(rec->debug_name, sizeof(rec->debug_name), "%s", d.debug_name);
    }

    dedicated = (d.flags & LNV_RENDER2D_IMAGE_DEDICATED) != 0u || d.format == LNV_RENDER2D_IMAGE_RGBA16F ||
                d.width > r->atlas_page_size / 2u ||
                d.height > r->atlas_page_size / 2u;
    rec->dedicated = dedicated;

    if (dedicated) {
        LnvGpuTextureDesc td;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = d.format == LNV_RENDER2D_IMAGE_A8 ? LNV_GPU_FORMAT_R8_UNORM
                    : d.format == LNV_RENDER2D_IMAGE_RGBA16F ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = d.width;
        td.height = d.height;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.array_layers = 1u;
        td.debug_name = rec->debug_name[0] != '\0' ? rec->debug_name : "render2d.image_dedicated";

        /* Create texture without initial GPU data; stage upload for next lnv_render2d_begin. */
        res = lnv_gpu_texture_create(r->device, &td, NULL, &rec->dedicated_tex);
        if (res != LNV_OK) {
            (void)lnv_handle_table_release(&r->images, handle_id);
            return res;
        }
        res = r2d_stage_image_upload(r, handle_id, rec, 0u, 0u, d.width, d.height, d.pixels, pitch);
        if (res != LNV_OK) {
            lnv_gpu_texture_destroy(r->device, rec->dedicated_tex);
            (void)lnv_handle_table_release(&r->images, handle_id);
            return res;
        }
    } else {
        uint16_t rw = (uint16_t)(d.width + 2u);
        uint16_t rh = (uint16_t)(d.height + 2u);
        lnv_r2d_atlas_reclaim_retired_(r);
        res = r2d_atlas_alloc_slot(r, d.format, rw, rh, &rec->array_idx, &rec->layer_idx,
                                   &rec->atlas_x, &rec->atlas_y);
        if (res == LNV_ERR_LIMIT_EXCEEDED && r->pending_free_count > 0u && !r->canvas_open) {
            /* If atlas is full because destroyed slots are awaiting GPU retirement, wait for ended frames. */
            if (lnv_gpu_wait_idle(r->device) == LNV_OK) {
                lnv_r2d_atlas_reclaim_retired_(r);
                res = r2d_atlas_alloc_slot(r, d.format, rw, rh, &rec->array_idx, &rec->layer_idx,
                                           &rec->atlas_x, &rec->atlas_y);
            }
        }
        if (res != LNV_OK) {
            (void)lnv_handle_table_release(&r->images, handle_id);
            return lnv_r2d_fail_(r, res, "lnv_render2d_image_create: atlas full for %ux%u image",
                                 (unsigned)d.width, (unsigned)d.height);
        }
        /* Always upload (even NULL -> transparent zeros) so reused atlas slots stay clean. */
        res = r2d_stage_image_upload(r, handle_id, rec, 0u, 0u, d.width, d.height, d.pixels, pitch);
        if (res != LNV_OK) {
            uint32_t fi = r2d_atlas_fmt_index(d.format);
            LnvR2dAtlasPage_ *p = &r->atlases[fi].arrays[rec->array_idx].pages[rec->layer_idx];
            r2d_page_free_rect(r, p, rec->atlas_x, rec->atlas_y, rw, rh);
            (void)lnv_handle_table_release(&r->images, handle_id);
            return res;
        }
    }

    out_image->id = handle_id;
    return LNV_OK;
}

LnvResult lnv_render2d_image_update(LnvRender2D *r, LnvRender2DImage image, uint32_t x, uint32_t y,
                                    uint32_t width, uint32_t height, const void *pixels, uint32_t row_pitch)
{
    LnvR2dImageRec_ *rec;
    uint32_t bpp, pitch;
    size_t min_pitch_sz = 0;

    if (r == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_gpu_device_is_lost(r->device)) {
        return lnv_r2d_fail_(r, LNV_ERR_DEVICE_LOST, "lnv_render2d_image_update: GPU device is lost");
    }
    if (image.id == 0u) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_update: null image handle");
    }
    rec = lnv_r2d_image_get_(r, image);
    if (rec == NULL) {
        return lnv_r2d_fail_(r, LNV_ERR_STALE_HANDLE, "lnv_render2d_image_update: stale image handle");
    }
    if (rec->drawing != NULL) return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "lnv_render2d_image_update: the image is a drawing and has no pixels");
    if (pixels == NULL || width == 0u || height == 0u) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_update: need pixels and non-zero size");
    }
    if (x > rec->width || y > rec->height || width > rec->width - x || height > rec->height - y) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_image_update: region (%u,%u %ux%u) outside %ux%u",
                             (unsigned)x, (unsigned)y, (unsigned)width, (unsigned)height,
                             (unsigned)rec->width, (unsigned)rec->height);
    }
    bpp = r2d_image_bpp(rec->format);
    if (lnv_mul_overflow_size((size_t)width, (size_t)bpp, &min_pitch_sz) || min_pitch_sz > UINT32_MAX) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_update: row pitch overflow");
    }
    pitch = row_pitch == 0u ? (uint32_t)min_pitch_sz : row_pitch;
    if (pitch < (uint32_t)min_pitch_sz) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_update: row_pitch %u < %u",
                             (unsigned)pitch, (unsigned)min_pitch_sz);
    }

    return r2d_stage_image_upload(r, image.id, rec, x, y, width, height, pixels, pitch);
}

void lnv_render2d_image_destroy(LnvRender2D *r, LnvRender2DImage image)
{
    LnvR2dImageRec_ *rec;
    if (r == NULL || image.id == 0u) return;
    rec = lnv_r2d_image_get_(r, image);
    if (rec == NULL) return;
    if (rec->drawing != NULL) {
        rec->drawing->ops->release(rec->drawing);
        (void)lnv_handle_table_release(&r->images, image.id);
        return;
    }

    r2d_cancel_uploads_for_image(r, image.id);

    if (rec->dedicated) {
        if (rec->dedicated_tex.id != 0u) {
            if (r->canvas_open) {
                /* Defer GPU texture destroy until after lnv_render2d_end submits (08#2). */
                if (r2d_enqueue_dedicated_destroy(r, rec->dedicated_tex) != LNV_OK) {
                    lnv_gpu_texture_destroy(r->device, rec->dedicated_tex);
                }
            } else {
                lnv_gpu_texture_destroy(r->device, rec->dedicated_tex);
            }
        }
    } else {
        uint16_t rw = (uint16_t)(rec->width + 2u);
        uint16_t rh = (uint16_t)(rec->height + 2u);
        if (rec->last_used_frame == 0u || lnv_gpu_completed_frame(r->device) >= rec->last_used_frame) {
            /* Never drawn on the GPU or its frame has already completed: safe to reclaim immediately. */
            uint32_t fi = r2d_atlas_fmt_index(rec->format);
            LnvR2dAtlasPage_ *p = &r->atlases[fi].arrays[rec->array_idx].pages[rec->layer_idx];
            r2d_page_free_rect(r, p, rec->atlas_x, rec->atlas_y, rw, rh);
        } else {
            LnvR2dPendingFree_ pf;
            pf.format = rec->format;
            pf.array_idx = rec->array_idx;
            pf.layer_idx = rec->layer_idx;
            pf.x = rec->atlas_x;
            pf.y = rec->atlas_y;
            pf.w = rw;
            pf.h = rh;
            pf.used_frame = rec->last_used_frame;
            if (r->pending_free_count == r->pending_free_cap) {
                lnv_r2d_atlas_reclaim_retired_(r);
            }
            if (r2d_enqueue_free(r, &pf) != LNV_OK) {
                /* Track orphaned in-flight alloc so the page still resets once GPU finishes (28#33). */
                uint32_t fi = r2d_atlas_fmt_index(rec->format);
                LnvR2dAtlasPage_ *p = &r->atlases[fi].arrays[rec->array_idx].pages[rec->layer_idx];
                p->orphaned_allocs++;
                if (rec->last_used_frame > p->orphaned_frame) p->orphaned_frame = rec->last_used_frame;
            }
        }
    }

    (void)lnv_handle_table_release(&r->images, image.id);
}

LnvResult lnv_render2d_image_size(const LnvRender2D *r, LnvRender2DImage image,
                                  uint32_t *out_width, uint32_t *out_height)
{
    const LnvR2dImageRec_ *rec;
    if (out_width != NULL) *out_width = 0u;
    if (out_height != NULL) *out_height = 0u;
    if (r == NULL || out_width == NULL || out_height == NULL || image.id == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_context_check_thread(r->ctx) != LNV_OK) {
        return LNV_ERR_WRONG_THREAD;
    }
    if (!r->images_init) return LNV_ERR_STALE_HANDLE;
    rec = (const LnvR2dImageRec_ *)lnv_handle_table_get(&r->images, image.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    *out_width = rec->width;
    *out_height = rec->height;
    return LNV_OK;
}
