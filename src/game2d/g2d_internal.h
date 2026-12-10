/*
 * Lunivect Game2D - internal shared structures across src/game2d/ translation units.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_G2D_INTERNAL_H
#define LUNIVECT_G2D_INTERNAL_H

#include "lunivect/game2d.h"

#include <math.h>
#include <string.h>

/* ==== Atlas / FrameAnim / TileMap / Emitter / Scene Internal Payloads ==================== */

typedef struct G2dAtlasRec_ {
    LnvRender2DImage image;
    LnvRect         *rects;
    char           **names;       /* optional per-region copied name strings (NULL if unnamed) */
    uint32_t        *name_lens;
    uint32_t         count;
} G2dAtlasRec_;

typedef struct G2dAnimRec_ {
    LnvRender2DImage image;
    LnvG2dAnimFrame *frames;
    uint32_t         count;
    int64_t          total_duration_ns;
    LnvG2dAnimPlayMode mode;
} G2dAnimRec_;

typedef struct G2dTileDrawEntry_ {
    LnvRect  src_px;
    LnvRect  dst;
    uint32_t col;
    uint32_t row;
    uint32_t flags; /* LNV_G2D_TILE_FLIP_H / _V */
} G2dTileDrawEntry_;

typedef struct G2dTileLayer_ {
    uint32_t         *cells;      /* width * height */
    G2dTileDrawEntry_ *cache;     /* compact sorted (row-major) non-empty draw entries */
    uint32_t          cache_count;
    uint32_t          cache_cap;
    uint32_t         *row_start;  /* height + 1 offsets into cache for O(1) row range lookup */
    bool              dirty;
} G2dTileLayer_;

typedef struct G2dTileMapRec_ {
    LnvG2dAtlas    tileset;
    uint32_t       width;
    uint32_t       height;
    uint32_t       layer_count;
    float          tile_width;
    float          tile_height;
    LnvVec2        origin;
    G2dTileLayer_ *layers;
} G2dTileMapRec_;

typedef struct G2dParticle_ {
    LnvVec2 pos;
    LnvVec2 vel;
    float   age_s;
    float   life_s;
    float   angle_rad;
    float   spin_rad;
} G2dParticle_;

typedef struct G2dEmitterRec_ {
    LnvG2dEmitterDesc desc;
    LnvVec2           position;
    bool              emitting;
    double            emit_accum;
    uint64_t          rng_state;
    G2dParticle_     *pool;
    uint32_t          alive;
} G2dEmitterRec_;

typedef struct G2dSceneRec_ {
    LnvG2dSceneLayerDesc layers[LNV_G2D_MAX_SCENE_LAYERS];
    uint32_t             layer_count;
} G2dSceneRec_;

typedef struct G2dSpriteSortItem_ {
    uint32_t index;
    int32_t  layer;
    uint32_t sort_key;
} G2dSpriteSortItem_;

struct LnvG2dWorld {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    LnvRender2D        *render2d;

    LnvHandleTable      atlases;
    LnvHandleTable      anims;
    LnvHandleTable      tilemaps;
    LnvHandleTable      emitters;
    LnvHandleTable      scenes;

    /* Reusable scratch buffers for steady-state zero-allocation sprite sorting */
    G2dSpriteSortItem_ *sort_a;
    G2dSpriteSortItem_ *sort_b;
    uint32_t            sort_cap;
};

/* Internal cleanup helpers called by lnv_g2d_world_destroy */
void g2d_tilemap_free_rec_(const LnvAllocator *alloc, G2dTileMapRec_ *tm);
void g2d_emitter_free_rec_(const LnvAllocator *alloc, G2dEmitterRec_ *em);

/* Deterministic SplitMix64 helper for camera shake and particle PRNG */
LNV_INLINE uint64_t g2d_splitmix64_(uint64_t *state)
{
    uint64_t z = (*state += UINT64_C(0x9E3779B97F4A7C15));
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31);
}

LNV_INLINE float g2d_rand01_(uint64_t *state)
{
    return (float)(g2d_splitmix64_(state) >> 40) * (1.0f / 16777216.0f);
}

#endif /* LUNIVECT_G2D_INTERNAL_H */
