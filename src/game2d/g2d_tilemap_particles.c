/*
 * Lunivect Game2D - multi-layer TileMap (dirty static draw cache + O(1) frustum culling)
 * and fixed-capacity deterministic CPU Particle Emitter (T4-G2D-01, RFC-0020 §5.3–§5.4).
 * SPDX-License-Identifier: MIT
 */
#include "g2d_internal.h"
#include "lunivect/core/overflow.h"

/* ==== 1. TileMap ========================================================================= */

void g2d_tilemap_free_rec_(const LnvAllocator *alloc, G2dTileMapRec_ *tm)
{
    uint32_t i;
    if (tm == NULL) return;
    if (tm->layers != NULL) {
        size_t cells_count = (size_t)tm->width * (size_t)tm->height;
        for (i = 0u; i < tm->layer_count; ++i) {
            G2dTileLayer_ *L = &tm->layers[i];
            if (L->cells != NULL) {
                lnv_free(alloc, L->cells, cells_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            }
            if (L->cache != NULL) {
                lnv_free(alloc, L->cache, (size_t)L->cache_cap * sizeof(G2dTileDrawEntry_),
                         LNV_ALIGNOF(G2dTileDrawEntry_));
            }
            if (L->row_start != NULL) {
                lnv_free(alloc, L->row_start, ((size_t)tm->height + 1u) * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            }
        }
        lnv_free(alloc, tm->layers, (size_t)tm->layer_count * sizeof(G2dTileLayer_), LNV_ALIGNOF(G2dTileLayer_));
    }
    memset(tm, 0, sizeof(*tm));
}

LnvResult lnv_g2d_tilemap_create(LnvG2dWorld *world, const LnvG2dTileMapDesc *desc,
                                 LnvG2dTileMap *out_map)
{
    uint64_t cell_count64;
    uint32_t i;
    uint64_t h = 0u;
    void *slot = NULL;
    G2dTileMapRec_ *tm;
    LnvResult r;

    if (out_map != NULL) out_map->id = 0u;
    if (world == NULL || desc == NULL || out_map == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->size != sizeof(LnvG2dTileMapDesc)) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->width == 0u || desc->height == 0u || desc->layer_count == 0u ||
        desc->layer_count > LNV_G2D_TILEMAP_MAX_LAYERS ||
        desc->tile_width <= 0.0f || desc->tile_height <= 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_mul_overflow_u64((uint64_t)desc->width, (uint64_t)desc->height, &cell_count64) ||
        cell_count64 > LNV_G2D_TILEMAP_MAX_CELLS) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (lnv_handle_table_get(&world->atlases, desc->tileset.id) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }

    r = lnv_handle_table_create(&world->tilemaps, &h, &slot);
    if (r != LNV_OK) return r;
    tm = (G2dTileMapRec_ *)slot;
    tm->tileset = desc->tileset;
    tm->width = desc->width;
    tm->height = desc->height;
    tm->layer_count = desc->layer_count;
    tm->tile_width = desc->tile_width;
    tm->tile_height = desc->tile_height;
    tm->origin = desc->origin;
    tm->layers = (G2dTileLayer_ *)lnv_alloc_array(world->alloc, desc->layer_count, sizeof(G2dTileLayer_),
                                                  LNV_ALIGNOF(G2dTileLayer_));
    if (tm->layers == NULL) {
        (void)lnv_handle_table_release(&world->tilemaps, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(tm->layers, 0, (size_t)desc->layer_count * sizeof(G2dTileLayer_));

    for (i = 0u; i < desc->layer_count; ++i) {
        tm->layers[i].cells = (uint32_t *)lnv_alloc_array(world->alloc, (size_t)cell_count64, sizeof(uint32_t),
                                                          LNV_ALIGNOF(uint32_t));
        tm->layers[i].row_start = (uint32_t *)lnv_alloc_array(world->alloc, (size_t)desc->height + 1u,
                                                              sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (tm->layers[i].cells == NULL || tm->layers[i].row_start == NULL) {
            g2d_tilemap_free_rec_(world->alloc, tm);
            (void)lnv_handle_table_release(&world->tilemaps, h);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(tm->layers[i].cells, 0, (size_t)cell_count64 * sizeof(uint32_t));
        memset(tm->layers[i].row_start, 0, ((size_t)desc->height + 1u) * sizeof(uint32_t));
        tm->layers[i].dirty = false;
    }

    out_map->id = h;
    return LNV_OK;
}

void lnv_g2d_tilemap_destroy(LnvG2dWorld *world, LnvG2dTileMap map)
{
    G2dTileMapRec_ *tm;
    if (world == NULL || map.id == 0u) return;
    tm = (G2dTileMapRec_ *)lnv_handle_table_get(&world->tilemaps, map.id);
    if (tm == NULL) return;
    g2d_tilemap_free_rec_(world->alloc, tm);
    (void)lnv_handle_table_release(&world->tilemaps, map.id);
}

LnvResult lnv_g2d_tilemap_set_tile(LnvG2dWorld *world, LnvG2dTileMap map,
                                   uint32_t layer, uint32_t x, uint32_t y, uint32_t tile)
{
    G2dTileMapRec_ *tm;
    if (world == NULL) return LNV_ERR_INVALID_ARGUMENT;
    tm = (G2dTileMapRec_ *)lnv_handle_table_get(&world->tilemaps, map.id);
    if (tm == NULL) return LNV_ERR_STALE_HANDLE;
    if (layer >= tm->layer_count || x >= tm->width || y >= tm->height) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    tm->layers[layer].cells[(size_t)y * (size_t)tm->width + (size_t)x] = tile;
    tm->layers[layer].dirty = true;
    return LNV_OK;
}

LnvResult lnv_g2d_tilemap_set_layer_data(LnvG2dWorld *world, LnvG2dTileMap map,
                                         uint32_t layer, const uint32_t *tiles, uint32_t count)
{
    G2dTileMapRec_ *tm;
    uint32_t expected;
    if (world == NULL || tiles == NULL) return LNV_ERR_INVALID_ARGUMENT;
    tm = (G2dTileMapRec_ *)lnv_handle_table_get(&world->tilemaps, map.id);
    if (tm == NULL) return LNV_ERR_STALE_HANDLE;
    expected = tm->width * tm->height;
    if (layer >= tm->layer_count || count != expected) return LNV_ERR_INVALID_ARGUMENT;
    memcpy(tm->layers[layer].cells, tiles, (size_t)expected * sizeof(uint32_t));
    tm->layers[layer].dirty = true;
    return LNV_OK;
}

static LnvResult g2d_tilemap_rebuild_layer_(const LnvAllocator *alloc, const G2dAtlasRec_ *atlas,
                                            const G2dTileMapRec_ *tm, G2dTileLayer_ *L)
{
    uint32_t row, col, non_empty = 0u, out_idx = 0u;
    size_t total = (size_t)tm->width * (size_t)tm->height;
    size_t i;

    for (i = 0u; i < total; ++i) {
        uint32_t tid = L->cells[i] & LNV_G2D_TILE_ID_MASK;
        if (tid != 0u && (tid - 1u) < atlas->count) {
            ++non_empty;
        }
    }

    if (non_empty > L->cache_cap) {
        uint32_t new_cap = L->cache_cap == 0u ? 64u : L->cache_cap;
        G2dTileDrawEntry_ *nc;
        while (new_cap < non_empty) {
            if (new_cap > (UINT32_MAX / 2u)) { new_cap = non_empty; break; }
            new_cap *= 2u;
        }
        nc = (G2dTileDrawEntry_ *)lnv_alloc_array(alloc, new_cap, sizeof(G2dTileDrawEntry_),
                                                  LNV_ALIGNOF(G2dTileDrawEntry_));
        if (nc == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (L->cache != NULL) {
            lnv_free(alloc, L->cache, (size_t)L->cache_cap * sizeof(G2dTileDrawEntry_),
                     LNV_ALIGNOF(G2dTileDrawEntry_));
        }
        L->cache = nc;
        L->cache_cap = new_cap;
    }

    for (row = 0u; row < tm->height; ++row) {
        L->row_start[row] = out_idx;
        for (col = 0u; col < tm->width; ++col) {
            uint32_t cell = L->cells[(size_t)row * (size_t)tm->width + (size_t)col];
            uint32_t tid = cell & LNV_G2D_TILE_ID_MASK;
            if (tid != 0u && (tid - 1u) < atlas->count) {
                G2dTileDrawEntry_ *de = &L->cache[out_idx++];
                de->src_px = atlas->rects[tid - 1u];
                de->dst = lnv_rect(tm->origin.x + (float)col * tm->tile_width,
                                   tm->origin.y + (float)row * tm->tile_height,
                                   tm->tile_width, tm->tile_height);
                de->col = col;
                de->row = row;
                de->flags = cell & (LNV_G2D_TILE_FLIP_H | LNV_G2D_TILE_FLIP_V);
            }
        }
    }
    L->row_start[tm->height] = out_idx;
    L->cache_count = out_idx;
    L->dirty = false;
    return LNV_OK;
}

LnvResult lnv_g2d_tilemap_draw(LnvG2dWorld *world, LnvCanvas *canvas,
                               const LnvG2dCamera2D *cam, LnvG2dTileMap map,
                               uint32_t layer_mask)
{
    G2dTileMapRec_ *tm;
    const G2dAtlasRec_ *atlas;
    uint32_t row_min = 0u, row_max, col_min = 0u, col_max;
    uint32_t l_idx;
    LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u);

    if (world == NULL || canvas == NULL) return LNV_ERR_INVALID_ARGUMENT;
    tm = (G2dTileMapRec_ *)lnv_handle_table_get(&world->tilemaps, map.id);
    if (tm == NULL) return LNV_ERR_STALE_HANDLE;
    atlas = (const G2dAtlasRec_ *)lnv_handle_table_get(&world->atlases, tm->tileset.id);
    if (atlas == NULL) return LNV_ERR_STALE_HANDLE;

    row_max = tm->height;
    col_max = tm->width;
    if (cam != NULL) {
        LnvRect vis = lnv_g2d_camera_visible_bounds(cam, 1.0f, 1.0f);
        float c0 = floorf((vis.x - tm->origin.x) / tm->tile_width);
        float c1 = ceilf((vis.x + vis.w - tm->origin.x) / tm->tile_width);
        float r0 = floorf((vis.y - tm->origin.y) / tm->tile_height);
        float r1 = ceilf((vis.y + vis.h - tm->origin.y) / tm->tile_height);
        if (c1 <= 0.0f || r1 <= 0.0f || c0 >= (float)tm->width || r0 >= (float)tm->height) {
            return LNV_OK; /* completely outside camera frustum */
        }
        col_min = c0 > 0.0f ? (uint32_t)c0 : 0u;
        col_max = c1 < (float)tm->width ? (uint32_t)c1 : tm->width;
        row_min = r0 > 0.0f ? (uint32_t)r0 : 0u;
        row_max = r1 < (float)tm->height ? (uint32_t)r1 : tm->height;
    }

    for (l_idx = 0u; l_idx < tm->layer_count; ++l_idx) {
        G2dTileLayer_ *L = &tm->layers[l_idx];
        uint32_t row;
        if (layer_mask != 0u && ((layer_mask & (1u << l_idx)) == 0u)) continue;
        if (L->dirty) {
            LnvResult rr = g2d_tilemap_rebuild_layer_(world->alloc, atlas, tm, L);
            if (rr != LNV_OK) return rr;
        }
        for (row = row_min; row < row_max; ++row) {
            uint32_t idx = L->row_start[row];
            uint32_t end = L->row_start[row + 1u];
            for (; idx < end; ++idx) {
                const G2dTileDrawEntry_ *de = &L->cache[idx];
                if (de->col < col_min) continue;
                if (de->col >= col_max) break;
                if (de->flags == 0u) {
                    lnv_canvas_draw_image(canvas, atlas->image, &de->src_px, de->dst, white,
                                          LNV_CANVAS_SAMPLING_NEAREST);
                } else {
                    float cx = de->dst.x + de->dst.w * 0.5f;
                    float cy = de->dst.y + de->dst.h * 0.5f;
                    float sx = (de->flags & LNV_G2D_TILE_FLIP_H) ? -1.0f : 1.0f;
                    float sy = (de->flags & LNV_G2D_TILE_FLIP_V) ? -1.0f : 1.0f;
                    LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(cx, cy), lnv_mat3_scale(sx, sy));
                    LnvRect local_dst = lnv_rect(-de->dst.w * 0.5f, -de->dst.h * 0.5f, de->dst.w, de->dst.h);
                    lnv_canvas_push_transform(canvas, &m);
                    lnv_canvas_draw_image(canvas, atlas->image, &de->src_px, local_dst, white,
                                          LNV_CANVAS_SAMPLING_NEAREST);
                    lnv_canvas_pop(canvas);
                }
            }
        }
    }
    return LNV_OK;
}

/* ==== 2. Fixed-Capacity CPU Particle Emitter ============================================= */

void g2d_emitter_free_rec_(const LnvAllocator *alloc, G2dEmitterRec_ *em)
{
    if (em == NULL) return;
    if (em->pool != NULL) {
        lnv_free(alloc, em->pool, (size_t)em->desc.max_particles * sizeof(G2dParticle_),
                 LNV_ALIGNOF(G2dParticle_));
    }
    memset(em, 0, sizeof(*em));
}

static void g2d_emitter_spawn_one_(G2dEmitterRec_ *em)
{
    G2dParticle_ *p;
    float r_life, r_speed, r_ang, r_spin, speed, ang;
    if (em->alive >= em->desc.max_particles) return;
    p = &em->pool[em->alive++];
    r_life = g2d_rand01_(&em->rng_state);
    r_speed = g2d_rand01_(&em->rng_state);
    r_ang = g2d_rand01_(&em->rng_state) - 0.5f;
    r_spin = g2d_rand01_(&em->rng_state);

    p->life_s = lnv_lerpf(em->desc.life_min_s, em->desc.life_max_s, r_life);
    if (p->life_s < 1e-4f) p->life_s = 1e-4f;
    p->age_s = 0.0f;
    speed = lnv_lerpf(em->desc.speed_min, em->desc.speed_max, r_speed);
    ang = em->desc.angle_rad + r_ang * em->desc.spread_rad;
    p->pos = em->desc.world_space ? em->position : lnv_vec2(0.0f, 0.0f);
    p->vel = lnv_vec2(cosf(ang) * speed, sinf(ang) * speed);
    p->angle_rad = 0.0f;
    p->spin_rad = lnv_lerpf(em->desc.spin_min_rad, em->desc.spin_max_rad, r_spin);
}

LnvResult lnv_g2d_emitter_create(LnvG2dWorld *world, const LnvG2dEmitterDesc *desc,
                                 LnvG2dEmitter *out_emitter)
{
    uint64_t h = 0u;
    void *slot = NULL;
    G2dEmitterRec_ *em;
    LnvResult r;

    if (out_emitter != NULL) out_emitter->id = 0u;
    if (world == NULL || desc == NULL || out_emitter == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->size != sizeof(LnvG2dEmitterDesc)) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->max_particles == 0u || desc->max_particles > LNV_G2D_MAX_PARTICLES) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (desc->life_min_s < 0.0f || desc->life_max_s < desc->life_min_s ||
        desc->rate_per_sec < 0.0f || desc->drag < 0.0f || desc->drag > 1.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    r = lnv_handle_table_create(&world->emitters, &h, &slot);
    if (r != LNV_OK) return r;
    em = (G2dEmitterRec_ *)slot;
    em->desc = *desc;
    em->emitting = desc->rate_per_sec > 0.0f;
    em->rng_state = desc->seed != 0u ? desc->seed : UINT64_C(0x4C4E565041525431);
    em->pool = (G2dParticle_ *)lnv_alloc_array(world->alloc, desc->max_particles, sizeof(G2dParticle_),
                                               LNV_ALIGNOF(G2dParticle_));
    if (em->pool == NULL) {
        (void)lnv_handle_table_release(&world->emitters, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    out_emitter->id = h;
    return LNV_OK;
}

void lnv_g2d_emitter_destroy(LnvG2dWorld *world, LnvG2dEmitter emitter)
{
    G2dEmitterRec_ *em;
    if (world == NULL || emitter.id == 0u) return;
    em = (G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    if (em == NULL) return;
    g2d_emitter_free_rec_(world->alloc, em);
    (void)lnv_handle_table_release(&world->emitters, emitter.id);
}

LnvResult lnv_g2d_emitter_set_position(LnvG2dWorld *world, LnvG2dEmitter emitter, LnvVec2 pos)
{
    G2dEmitterRec_ *em;
    if (world == NULL) return LNV_ERR_INVALID_ARGUMENT;
    em = (G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    if (em == NULL) return LNV_ERR_STALE_HANDLE;
    em->position = pos;
    return LNV_OK;
}

LnvResult lnv_g2d_emitter_set_emitting(LnvG2dWorld *world, LnvG2dEmitter emitter, bool emitting)
{
    G2dEmitterRec_ *em;
    if (world == NULL) return LNV_ERR_INVALID_ARGUMENT;
    em = (G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    if (em == NULL) return LNV_ERR_STALE_HANDLE;
    em->emitting = emitting;
    return LNV_OK;
}

LnvResult lnv_g2d_emitter_burst(LnvG2dWorld *world, LnvG2dEmitter emitter, uint32_t count)
{
    G2dEmitterRec_ *em;
    uint32_t i;
    if (world == NULL) return LNV_ERR_INVALID_ARGUMENT;
    em = (G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    if (em == NULL) return LNV_ERR_STALE_HANDLE;
    for (i = 0u; i < count && em->alive < em->desc.max_particles; ++i) {
        g2d_emitter_spawn_one_(em);
    }
    return LNV_OK;
}

LnvResult lnv_g2d_emitter_step(LnvG2dWorld *world, LnvG2dEmitter emitter, int64_t dt_ns)
{
    G2dEmitterRec_ *em;
    float dt_s, damp;
    uint32_t i;

    if (world == NULL || dt_ns < 0) return LNV_ERR_INVALID_ARGUMENT;
    em = (G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    if (em == NULL) return LNV_ERR_STALE_HANDLE;
    if (dt_ns == 0) return LNV_OK;

    dt_s = (float)((double)dt_ns * 1e-9);
    damp = em->desc.drag > 0.0f ? powf(1.0f - em->desc.drag, dt_s) : 1.0f;

    i = 0u;
    while (i < em->alive) {
        G2dParticle_ *p = &em->pool[i];
        p->age_s += dt_s;
        if (p->age_s >= p->life_s) {
            em->pool[i] = em->pool[--em->alive];
            continue;
        }
        p->vel.x = (p->vel.x + em->desc.gravity.x * dt_s) * damp;
        p->vel.y = (p->vel.y + em->desc.gravity.y * dt_s) * damp;
        p->pos.x += p->vel.x * dt_s;
        p->pos.y += p->vel.y * dt_s;
        p->angle_rad += p->spin_rad * dt_s;
        ++i;
    }

    if (em->emitting && em->desc.rate_per_sec > 0.0f) {
        uint32_t to_spawn;
        em->emit_accum += (double)em->desc.rate_per_sec * (double)dt_s;
        to_spawn = (uint32_t)floor(em->emit_accum);
        em->emit_accum -= (double)to_spawn;
        for (i = 0u; i < to_spawn && em->alive < em->desc.max_particles; ++i) {
            g2d_emitter_spawn_one_(em);
        }
    }
    return LNV_OK;
}

static uint8_t g2d_lerp_u8_(uint8_t a, uint8_t b, float t)
{
    float v = lnv_lerpf((float)a, (float)b, t) + 0.5f;
    if (v < 0.0f) return 0u;
    if (v > 255.0f) return 255u;
    return (uint8_t)v;
}

LnvResult lnv_g2d_emitter_draw(LnvG2dWorld *world, LnvCanvas *canvas,
                               const LnvG2dCamera2D *cam, LnvG2dEmitter emitter)
{
    const G2dEmitterRec_ *em;
    LnvRect vis = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    bool do_cull = (cam != NULL);
    bool has_image;
    bool has_src;
    uint32_t i;

    if (world == NULL || canvas == NULL) return LNV_ERR_INVALID_ARGUMENT;
    em = (const G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    if (em == NULL) return LNV_ERR_STALE_HANDLE;
    if (em->alive == 0u) return LNV_OK;

    if (do_cull) {
        vis = lnv_g2d_camera_visible_bounds(cam, 1.0f, 1.0f);
    }
    has_image = em->desc.image.id != 0u;
    has_src = em->desc.src_px.w > 0.0f && em->desc.src_px.h > 0.0f;

    lnv_canvas_push_blend(canvas, em->desc.blend);
    for (i = 0u; i < em->alive; ++i) {
        const G2dParticle_ *p = &em->pool[i];
        float t = lnv_clampf(p->age_s / p->life_s, 0.0f, 1.0f);
        float sz = lnv_lerpf(em->desc.size_start, em->desc.size_end, t);
        float half = sz * 0.5f;
        float px = em->desc.world_space ? p->pos.x : (em->position.x + p->pos.x);
        float py = em->desc.world_space ? p->pos.y : (em->position.y + p->pos.y);
        LnvColor8 col;
        if (sz <= 0.0f) continue;
        if (do_cull && (px + half < vis.x || px - half > vis.x + vis.w ||
                        py + half < vis.y || py - half > vis.y + vis.h)) {
            continue;
        }
        col.r = g2d_lerp_u8_(em->desc.color_start.r, em->desc.color_end.r, t);
        col.g = g2d_lerp_u8_(em->desc.color_start.g, em->desc.color_end.g, t);
        col.b = g2d_lerp_u8_(em->desc.color_start.b, em->desc.color_end.b, t);
        col.a = g2d_lerp_u8_(em->desc.color_start.a, em->desc.color_end.a, t);

        if (!has_image) {
            LnvPaint paint = lnv_paint_solid(col);
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(px - half, py - half, sz, sz),
                                         lnv_corner_radii(half), &paint);
        } else if (p->angle_rad == 0.0f) {
            LnvRect dst = lnv_rect(px - half, py - half, sz, sz);
            lnv_canvas_draw_image(canvas, em->desc.image, has_src ? &em->desc.src_px : NULL,
                                  dst, col, LNV_CANVAS_SAMPLING_LINEAR);
        } else {
            LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(px, py), lnv_mat3_rotate(p->angle_rad));
            LnvRect dst = lnv_rect(-half, -half, sz, sz);
            lnv_canvas_push_transform(canvas, &m);
            lnv_canvas_draw_image(canvas, em->desc.image, has_src ? &em->desc.src_px : NULL,
                                  dst, col, LNV_CANVAS_SAMPLING_LINEAR);
            lnv_canvas_pop(canvas);
        }
    }
    lnv_canvas_pop(canvas);
    return LNV_OK;
}

uint32_t lnv_g2d_emitter_alive_count(const LnvG2dWorld *world, LnvG2dEmitter emitter)
{
    const G2dEmitterRec_ *em;
    if (world == NULL || emitter.id == 0u) return 0u;
    em = (const G2dEmitterRec_ *)lnv_handle_table_get(&world->emitters, emitter.id);
    return em != NULL ? em->alive : 0u;
}
