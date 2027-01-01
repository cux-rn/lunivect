/*
 * Lunivect Render2D + Text - glyph cache, A8 atlas batching, >96 px outline path cache & drawing.
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"
#include "text_draw_ex.h"
#include "lunivect/core/overflow.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN
uint32_t lnv_text_layout_decoration_line_(const LnvTextLayout *layout, uint32_t index);
LNV_EXTERN_C_END

#define LNV_R2D_GLYPH_LARGE_PX 96.0f
#define LNV_R2D_OUTLINE_LARGE_PX 256.0f   /* outlines are pictures up to here: a path of them takes much longer */
#define LNV_R2D_OUTLINE_WIDE_PX 64.0f
#define LNV_R2D_GLYPH_INIT_CAP 1024u
#define LNV_R2D_GLYPH_MESH_CAP 256u
#define LNV_R2D_GLYPH_MESH_BUDGET_BYTES (8u * 1024u * 1024u)
#define LNV_R2D_GLYPH_MESH_MAX_SINGLE_BYTES (LNV_R2D_GLYPH_MESH_BUDGET_BYTES / 8u)
#define LNV_R2D_MAX_DOTTED_DOTS 4096u
#define LNV_R2D_WAVE_CACHE_CAP 8u

typedef struct LnvR2dWaveEntry_ {
    double step;
    float amp;
    float width;
    float m[4];
    uint64_t lru_tick;
    LnvR2dWavePeriod_ *period;
} LnvR2dWaveEntry_;

typedef struct LnvR2dGlyphKey_ {
    uint32_t face_id;
    uint32_t glyph_id;
    uint32_t size_px_q4;
    uint32_t fg_rgba;      /* packed RGBA8 when has_fg != 0; 0 otherwise */
    uint8_t subpixel_x;
    uint8_t mode;
    uint8_t hinting;
    uint8_t synthesis;
    uint8_t has_fg;
    uint16_t spread_q8;    /* of an outline, 1/8 pixel; 0: the letter */
} LnvR2dGlyphKey_;

typedef struct LnvR2dGlyphEntry_ {
    LnvR2dGlyphKey_ key;
    uint64_t hash;
    int32_t left;
    int32_t top;
    uint16_t w;
    uint16_t h;
    uint16_t atlas_x;
    uint16_t atlas_y;
    uint16_t layer_idx;
    uint8_t array_idx;
    uint8_t flags; /* LNV_R2D_GE_* */
    uint32_t page_gen;
} LnvR2dGlyphEntry_;

#define LNV_R2D_GE_OCCUPIED 0x1u
#define LNV_R2D_GE_BLANK    0x2u
#define LNV_R2D_GE_RGBA8    0x4u
#define LNV_R2D_GE_USES_FG  0x8u

typedef struct LnvR2dGlyphMeshKey_ {
    uint32_t face_id;
    uint32_t glyph_id;
    uint32_t size_px_q4;
    uint32_t synthesis;
} LnvR2dGlyphMeshKey_;

typedef struct LnvR2dGlyphMeshEntry_ {
    LnvR2dGlyphMeshKey_ key;
    uint64_t hash;
    uint64_t lru_tick;
    LnvR2dTessVert_ *verts;
    uint32_t tri_count;
    uint32_t vert_cap;
    float min_px, min_py, max_px, max_py;
    bool occupied;
    bool blank;
    bool bad;
} LnvR2dGlyphMeshEntry_;

typedef struct LnvR2dGlyphCache_ {
    LnvR2dGlyphEntry_ *entries;
    uint32_t cap;
    uint32_t count;
    LnvR2dGlyphEntry_ *scratch; /* reusable compaction buffer on page eviction */
    uint32_t scratch_cap;

    LnvR2dGlyphMeshEntry_ meshes[LNV_R2D_GLYPH_MESH_CAP];
    uint64_t mesh_lru_tick;
    size_t mesh_bytes;

    /* Per-face once-only warning tracker for malformed glyphs (RFC-0008 §8). */
    uint32_t *warned_faces;
    uint32_t warned_face_count;
    uint32_t warned_face_cap;

    /* Per-frame once-only warning stamp when all glyph atlas layers are genuinely full. */
    uint64_t atlas_full_warn_frame;

    /* Single-period cached wave meshes for wavy text decorations (KI-2241). */
    LnvR2dWaveEntry_ waves[LNV_R2D_WAVE_CACHE_CAP];
    uint64_t wave_lru_tick;
    uint64_t wave_builds;
    uint64_t wave_hits;
} LnvR2dGlyphCache_;

/* ---- Hashing & key equality ------------------------------------------------------------------ */

static uint32_t r2d_glyph_pack_fg_rgb(LnvColor8 c)
{
    /* Foreground alpha is applied once on the RGBA8 quad (alongside canvas->opacity) so
     * USES_FOREGROUND glyphs do not double-apply run->color.a and alpha fades hit the cache. */
    return (uint32_t)c.r | ((uint32_t)c.g << 8) | ((uint32_t)c.b << 16) | (255u << 24);
}

static uint64_t r2d_glyph_hash_key(const LnvR2dGlyphKey_ *k)
{
    uint64_t h = 14695981039346656037ULL;
    uint32_t packed = ((uint32_t)k->subpixel_x) |
                      ((uint32_t)k->mode << 8) |
                      ((uint32_t)k->hinting << 16) |
                      ((uint32_t)k->synthesis << 24);
    h = (h ^ (uint64_t)k->face_id) * 1099511628211ULL;
    h = (h ^ (uint64_t)k->glyph_id) * 1099511628211ULL;
    h = (h ^ ((uint64_t)k->size_px_q4 | ((uint64_t)k->spread_q8 << 32))) * 1099511628211ULL;
    h = (h ^ (uint64_t)packed) * 1099511628211ULL;
    if (k->has_fg != 0u) {
        h = (h ^ ((uint64_t)k->fg_rgba | (1ULL << 32))) * 1099511628211ULL;
    }
    return h == 0u ? 1u : h;
}

static bool r2d_glyph_key_eq(const LnvR2dGlyphKey_ *a, const LnvR2dGlyphKey_ *b)
{
    return a->face_id == b->face_id &&
           a->glyph_id == b->glyph_id &&
           a->size_px_q4 == b->size_px_q4 &&
           a->subpixel_x == b->subpixel_x &&
           a->mode == b->mode &&
           a->hinting == b->hinting &&
           a->synthesis == b->synthesis &&
           a->has_fg == b->has_fg &&
           a->fg_rgba == b->fg_rgba &&
           a->spread_q8 == b->spread_q8;
}

static void r2d_glyph_warn_bad_face_once(LnvRender2D *r, LnvR2dGlyphCache_ *gc, uint32_t face_id,
                                         const LnvFontFace *face, uint32_t gid, LnvResult err)
{
    uint32_t i;
    for (i = 0u; i < gc->warned_face_count; ++i) {
        if (gc->warned_faces[i] == face_id) return;
    }
    if (gc->warned_face_count == gc->warned_face_cap) {
        uint32_t nc = gc->warned_face_cap == 0u ? 16u : gc->warned_face_cap * 2u;
        size_t bytes = 0u;
        if (nc > gc->warned_face_cap && !lnv_mul_overflow_size((size_t)nc, sizeof(uint32_t), &bytes)) {
            uint32_t *na = (uint32_t *)lnv_realloc(r->alloc, gc->warned_faces,
                                                   (size_t)gc->warned_face_cap * sizeof(uint32_t), bytes,
                                                   LNV_R2D_ALIGNOF(uint32_t));
            if (na != NULL) {
                gc->warned_faces = na;
                gc->warned_face_cap = nc;
            }
        }
    }
    if (gc->warned_face_count < gc->warned_face_cap) {
        gc->warned_faces[gc->warned_face_count++] = face_id;
    }
    if (r->ctx != NULL) {
        lnv_log_write(lnv_context_log_sink(r->ctx), LNV_LOG_WARN, "render2d", __FILE__, __LINE__,
                      "skipping malformed glyph %u in face '%s' (id=%u, err=%d)",
                      (unsigned)gid, lnv_font_face_family(face), (unsigned)face_id, (int)err);
    }
}

static uint64_t r2d_glyph_mesh_hash(const LnvR2dGlyphMeshKey_ *k)
{
    uint64_t h = 14695981039346656037ULL;
    h = (h ^ (uint64_t)k->face_id) * 1099511628211ULL;
    h = (h ^ (uint64_t)k->glyph_id) * 1099511628211ULL;
    h = (h ^ (uint64_t)k->size_px_q4) * 1099511628211ULL;
    h = (h ^ (uint64_t)k->synthesis) * 1099511628211ULL;
    return h == 0u ? 1u : h;
}

static bool r2d_glyph_mesh_eq(const LnvR2dGlyphMeshKey_ *a, const LnvR2dGlyphMeshKey_ *b)
{
    return a->face_id == b->face_id &&
           a->glyph_id == b->glyph_id &&
           a->size_px_q4 == b->size_px_q4 &&
           a->synthesis == b->synthesis;
}

/* ---- Cache lifecycle ------------------------------------------------------------------------- */

static LnvR2dGlyphCache_ *r2d_glyph_ensure_cache(LnvRender2D *r)
{
    LnvR2dGlyphCache_ *gc = (LnvR2dGlyphCache_ *)r->glyph_cache;
    if (gc != NULL) return gc;
    gc = (LnvR2dGlyphCache_ *)lnv_r2d_alloc_zero_(r->alloc, sizeof(LnvR2dGlyphCache_), LNV_R2D_ALIGNOF(LnvR2dGlyphCache_));
    if (gc == NULL) return NULL;
    gc->entries = (LnvR2dGlyphEntry_ *)lnv_r2d_alloc_zero_(r->alloc,
                                                           (size_t)LNV_R2D_GLYPH_INIT_CAP * sizeof(LnvR2dGlyphEntry_),
                                                           LNV_R2D_ALIGNOF(LnvR2dGlyphEntry_));
    if (gc->entries == NULL) {
        lnv_free(r->alloc, gc, sizeof(LnvR2dGlyphCache_), LNV_R2D_ALIGNOF(LnvR2dGlyphCache_));
        return NULL;
    }
    gc->cap = LNV_R2D_GLYPH_INIT_CAP;
    gc->count = 0u;
    r->glyph_cache = gc;
    return gc;
}

void lnv_r2d_glyph_destroy_(LnvRender2D *r)
{
    LnvR2dGlyphCache_ *gc;
    uint32_t i;
    if (r == NULL || r->glyph_cache == NULL) return;
    gc = (LnvR2dGlyphCache_ *)r->glyph_cache;
    if (gc->entries != NULL) {
        lnv_free(r->alloc, gc->entries, (size_t)gc->cap * sizeof(LnvR2dGlyphEntry_), LNV_R2D_ALIGNOF(LnvR2dGlyphEntry_));
    }
    if (gc->scratch != NULL) {
        lnv_free(r->alloc, gc->scratch, (size_t)gc->scratch_cap * sizeof(LnvR2dGlyphEntry_),
                 LNV_R2D_ALIGNOF(LnvR2dGlyphEntry_));
    }
    for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
        if (gc->meshes[i].verts != NULL) {
            lnv_free(r->alloc, gc->meshes[i].verts, (size_t)gc->meshes[i].vert_cap * sizeof(LnvR2dTessVert_),
                     LNV_R2D_ALIGNOF(LnvR2dTessVert_));
        }
    }
    for (i = 0u; i < LNV_R2D_WAVE_CACHE_CAP; ++i) {
        if (gc->waves[i].period != NULL) {
            lnv_r2d_wave_period_free_(r->alloc, gc->waves[i].period);
        }
    }
    if (gc->warned_faces != NULL) {
        lnv_free(r->alloc, gc->warned_faces, (size_t)gc->warned_face_cap * sizeof(uint32_t),
                 LNV_R2D_ALIGNOF(uint32_t));
    }
    lnv_free(r->alloc, gc, sizeof(LnvR2dGlyphCache_), LNV_R2D_ALIGNOF(LnvR2dGlyphCache_));
    r->glyph_cache = NULL;
}

static void r2d_glyph_mesh_free_slot(LnvRender2D *r, LnvR2dGlyphCache_ *gc, LnvR2dGlyphMeshEntry_ *me)
{
    if (me->verts != NULL) {
        size_t bytes = (size_t)me->vert_cap * sizeof(LnvR2dTessVert_);
        lnv_free(r->alloc, me->verts, bytes, LNV_R2D_ALIGNOF(LnvR2dTessVert_));
        me->verts = NULL;
        me->vert_cap = 0u;
        gc->mesh_bytes = (gc->mesh_bytes >= bytes) ? (gc->mesh_bytes - bytes) : 0u;
    }
    me->tri_count = 0u;
    me->occupied = false;
    me->blank = false;
    me->bad = false;
}

void lnv_r2d_glyph_on_recovery_(LnvRender2D *r)
{
    LnvR2dGlyphCache_ *gc;
    uint32_t i;
    if (r == NULL || r->glyph_cache == NULL) return;
    gc = (LnvR2dGlyphCache_ *)r->glyph_cache;
    if (gc->entries != NULL && gc->cap > 0u) {
        memset(gc->entries, 0, (size_t)gc->cap * sizeof(LnvR2dGlyphEntry_));
    }
    gc->count = 0u;
    for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
        r2d_glyph_mesh_free_slot(r, gc, &gc->meshes[i]);
    }
    gc->atlas_full_warn_frame = 0u;
}

size_t lnv_r2d_glyph_mesh_cache_bytes_(const LnvRender2D *r)
{
    const LnvR2dGlyphCache_ *gc;
    if (r == NULL || r->glyph_cache == NULL) return 0u;
    gc = (const LnvR2dGlyphCache_ *)r->glyph_cache;
    return gc->mesh_bytes;
}

uint32_t lnv_r2d_glyph_mesh_bad_count_(const LnvRender2D *r)
{
    const LnvR2dGlyphCache_ *gc;
    uint32_t i, n = 0u;
    if (r == NULL || r->glyph_cache == NULL) return 0u;
    gc = (const LnvR2dGlyphCache_ *)r->glyph_cache;
    for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
        if (gc->meshes[i].occupied && gc->meshes[i].bad) n++;
    }
    return n;
}

static LnvResult r2d_glyph_cache_grow(LnvRender2D *r, LnvR2dGlyphCache_ *gc)
{
    uint32_t new_cap = gc->cap * 2u;
    size_t new_bytes = 0u;
    LnvR2dGlyphEntry_ *ne;
    uint32_t i, mask;

    if (new_cap < gc->cap || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dGlyphEntry_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    ne = (LnvR2dGlyphEntry_ *)lnv_r2d_alloc_zero_(r->alloc, new_bytes, LNV_R2D_ALIGNOF(LnvR2dGlyphEntry_));
    if (ne == NULL) return LNV_ERR_OUT_OF_MEMORY;

    mask = new_cap - 1u;
    for (i = 0u; i < gc->cap; ++i) {
        if ((gc->entries[i].flags & LNV_R2D_GE_OCCUPIED) != 0u) {
            uint32_t slot = (uint32_t)gc->entries[i].hash & mask;
            while ((ne[slot].flags & LNV_R2D_GE_OCCUPIED) != 0u) {
                slot = (slot + 1u) & mask;
            }
            ne[slot] = gc->entries[i];
        }
    }
    lnv_free(r->alloc, gc->entries, (size_t)gc->cap * sizeof(LnvR2dGlyphEntry_), LNV_R2D_ALIGNOF(LnvR2dGlyphEntry_));
    gc->entries = ne;
    gc->cap = new_cap;
    return LNV_OK;
}

static LnvR2dGlyphEntry_ *r2d_glyph_cache_find(LnvR2dGlyphCache_ *gc, const LnvR2dGlyphKey_ *key, uint64_t hash)
{
    uint32_t mask = gc->cap - 1u;
    uint32_t slot = (uint32_t)hash & mask;
    for (;;) {
        LnvR2dGlyphEntry_ *e = &gc->entries[slot];
        if ((e->flags & LNV_R2D_GE_OCCUPIED) == 0u) return NULL;
        if (e->hash == hash && r2d_glyph_key_eq(&e->key, key)) return e;
        slot = (slot + 1u) & mask;
    }
}

static LnvResult r2d_glyph_cache_insert(LnvRender2D *r, LnvR2dGlyphCache_ *gc, const LnvR2dGlyphEntry_ *entry)
{
    uint32_t mask, slot;
    if ((gc->count + 1u) * 3u > gc->cap * 2u) {
        LnvResult res = r2d_glyph_cache_grow(r, gc);
        if (res != LNV_OK) return res;
    }
    mask = gc->cap - 1u;
    slot = (uint32_t)entry->hash & mask;
    while ((gc->entries[slot].flags & LNV_R2D_GE_OCCUPIED) != 0u) {
        if (gc->entries[slot].hash == entry->hash && r2d_glyph_key_eq(&gc->entries[slot].key, &entry->key)) {
            gc->entries[slot] = *entry;
            return LNV_OK;
        }
        slot = (slot + 1u) & mask;
    }
    gc->entries[slot] = *entry;
    gc->count++;
    return LNV_OK;
}

/* Remove all entries residing on evicted page (fmt_idx, ev_arr, ev_layer) and rebuild cleanly
 * without tombstones. Also drops blank entries (and USES_FG sentinels on RGBA8 eviction) so they
 * cannot accumulate unboundedly during zoom animations (PR #67 follow-up). */
static void r2d_glyph_cache_evict_page(LnvRender2D *r, LnvR2dGlyphCache_ *gc, uint32_t fmt_idx,
                                       uint8_t ev_arr, uint16_t ev_layer)
{
    uint32_t i, keep = 0u, mask;
    if (gc->count == 0u) return;

    if (gc->scratch_cap < gc->count) {
        uint32_t new_cap = gc->cap;
        size_t bytes = 0u;
        LnvR2dGlyphEntry_ *nb;
        if (!lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dGlyphEntry_), &bytes)) {
            nb = (LnvR2dGlyphEntry_ *)lnv_realloc(r->alloc, gc->scratch,
                                                  (size_t)gc->scratch_cap * sizeof(LnvR2dGlyphEntry_),
                                                  bytes, LNV_R2D_ALIGNOF(LnvR2dGlyphEntry_));
            if (nb != NULL) {
                gc->scratch = nb;
                gc->scratch_cap = new_cap;
            }
        }
    }

    if (gc->scratch != NULL && gc->scratch_cap >= gc->count) {
        for (i = 0u; i < gc->cap; ++i) {
            const LnvR2dGlyphEntry_ *e = &gc->entries[i];
            uint32_t e_fmt;
            if ((e->flags & LNV_R2D_GE_OCCUPIED) == 0u) continue;
            if ((e->flags & LNV_R2D_GE_BLANK) != 0u) continue;
            if ((e->flags & LNV_R2D_GE_USES_FG) != 0u) continue;
            e_fmt = (e->flags & LNV_R2D_GE_RGBA8) != 0u ? LNV_R2D_ATLAS_FMT_RGBA8 : LNV_R2D_ATLAS_FMT_A8;
            if (e_fmt == fmt_idx && e->array_idx == ev_arr && e->layer_idx == ev_layer) {
                continue;
            }
            gc->scratch[keep++] = *e;
        }
        memset(gc->entries, 0, (size_t)gc->cap * sizeof(LnvR2dGlyphEntry_));
        gc->count = 0u;
        mask = gc->cap - 1u;
        for (i = 0u; i < keep; ++i) {
            uint32_t slot = (uint32_t)gc->scratch[i].hash & mask;
            while ((gc->entries[slot].flags & LNV_R2D_GE_OCCUPIED) != 0u) {
                slot = (slot + 1u) & mask;
            }
            gc->entries[slot] = gc->scratch[i];
            gc->count++;
            /* Re-establish the colorless USES_FG sentinel for every surviving foreground-dependent entry
             * so glyphs on other live RGBA8 pages keep hitting the cache without leaking stale sentinels. */
            if (gc->scratch[i].key.has_fg != 0u) {
                LnvR2dGlyphKey_ bk = gc->scratch[i].key;
                uint64_t bh;
                bk.has_fg = 0u;
                bk.fg_rgba = 0u;
                bh = r2d_glyph_hash_key(&bk);
                if (r2d_glyph_cache_find(gc, &bk, bh) == NULL) {
                    uint32_t sslot = (uint32_t)bh & mask;
                    while ((gc->entries[sslot].flags & LNV_R2D_GE_OCCUPIED) != 0u) {
                        sslot = (sslot + 1u) & mask;
                    }
                    memset(&gc->entries[sslot], 0, sizeof(gc->entries[sslot]));
                    gc->entries[sslot].key = bk;
                    gc->entries[sslot].hash = bh;
                    gc->entries[sslot].flags = LNV_R2D_GE_OCCUPIED | LNV_R2D_GE_USES_FG;
                    gc->count++;
                }
            }
        }
    } else {
        /* Fallback under extreme OOM: clear the entire table so no stale page entry survives. */
        memset(gc->entries, 0, (size_t)gc->cap * sizeof(LnvR2dGlyphEntry_));
        gc->count = 0u;
    }
}

void lnv_r2d_glyph_cache_evict_page_(LnvRender2D *r, uint32_t fmt_idx, uint8_t ev_arr, uint16_t ev_layer)
{
    LnvR2dGlyphCache_ *gc;
    if (r == NULL || r->glyph_cache == NULL) return;
    gc = (LnvR2dGlyphCache_ *)r->glyph_cache;
    r2d_glyph_cache_evict_page(r, gc, fmt_idx, ev_arr, ev_layer);
}

/* ---- Large glyph (>96 physical px) outline drawing + triangulation cache --------------------- */

static LnvResult r2d_glyph_draw_outline_direct(LnvCanvas *c, LnvTextEngine *engine, const LnvGlyphRun *run,
                                               uint32_t glyph_id, LnvVec2 pen_dip, const LnvMat3 *mp)
{
    LnvPathData path;
    LnvMat3 m_glyph;
    LnvR2dTessMesh_ mesh;
    LnvResult res;

    res = lnv_text_glyph_outline(engine, run->face, glyph_id, run->size, run->synthesis, &path);
    if (res != LNV_OK) return res;
    if (path.verb_count == 0u || path.point_count == 0u) return LNV_OK;

    /* Build DIP->phys transform shifted to pen_dip: mp * Translate(pen_dip). */
    m_glyph = *mp;
    m_glyph.m[6] = mp->m[0] * pen_dip.x + mp->m[3] * pen_dip.y + mp->m[6];
    m_glyph.m[7] = mp->m[1] * pen_dip.x + mp->m[4] * pen_dip.y + mp->m[7];

    res = lnv_r2d_path_tessellate_fill_(&c->r2d->frame_arena, &path, LNV_FILL_NONZERO, &m_glyph, true, &mesh);
    if (res != LNV_OK) return res;
    if (mesh.tri_count > 0u) {
        lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, 0.0f, 0.0f, run->color);
    }
    return LNV_OK;
}

static void r2d_glyph_mesh_cache_store_bad(LnvRender2D *r, LnvR2dGlyphCache_ *gc, const LnvR2dGlyphMeshKey_ *mk,
                                           uint64_t h)
{
    uint32_t i, slot = LNV_R2D_GLYPH_MESH_CAP;
    uint64_t oldest_tick = UINT64_MAX;
    LnvR2dGlyphMeshEntry_ *me;

    for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
        me = &gc->meshes[i];
        if (me->occupied && me->hash == h && r2d_glyph_mesh_eq(&me->key, mk)) {
            slot = i;
            break;
        }
        if (!me->occupied) {
            if (slot == LNV_R2D_GLYPH_MESH_CAP || gc->meshes[slot].occupied) {
                slot = i;
            }
        } else if (slot == LNV_R2D_GLYPH_MESH_CAP || (gc->meshes[slot].occupied && me->lru_tick < oldest_tick)) {
            oldest_tick = me->lru_tick;
            slot = i;
        }
    }
    if (slot == LNV_R2D_GLYPH_MESH_CAP) return;
    me = &gc->meshes[slot];
    r2d_glyph_mesh_free_slot(r, gc, me);
    me->key = *mk;
    me->hash = h;
    me->lru_tick = ++gc->mesh_lru_tick;
    me->occupied = true;
    me->blank = true;
    me->bad = true;
}

static bool r2d_glyph_mesh_cache_is_bad(LnvR2dGlyphCache_ *gc, const LnvR2dGlyphMeshKey_ *mk, uint64_t h)
{
    uint32_t i;
    for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
        LnvR2dGlyphMeshEntry_ *me = &gc->meshes[i];
        if (me->occupied && me->hash == h && r2d_glyph_mesh_eq(&me->key, mk)) {
            if (me->bad) {
                me->lru_tick = ++gc->mesh_lru_tick;
                return true;
            }
            return false;
        }
    }
    return false;
}

/* The row of pixels that a baseline stands on. In the middle between two it is the lower one, also when it is above the middle by less than
 * what a multiplication and an addition may be off: ARM does the two with one rounding, x64 with two, and the same text has to be in the same
 * row on both. */
static float r2d_glyph_row_(float y_px) { return floorf(y_px + (0.5f + 1.0f / 256.0f)); }

static uint32_t r2d_glyph_size_q4_(float size_px)
{
    float q = floorf(size_px * 4.0f + 0.5f);
    if (!(q > 0.0f)) return 1u;
    if (q >= 4294967040.0f) return UINT32_MAX; /* largest IEEE-754 float strictly < 2^32 (08#5) */
    return (uint32_t)q;
}

static LnvResult r2d_glyph_draw_outline_cached(LnvCanvas *c, LnvR2dGlyphCache_ *gc, LnvTextEngine *engine,
                                               const LnvGlyphRun *run, uint32_t glyph_id,
                                               uint32_t face_id, float eff_scale,
                                               float pen_px_x, float pen_px_y, bool *out_skipped)
{
    LnvR2dGlyphMeshKey_ mk;
    uint64_t h;
    uint32_t i, slot = LNV_R2D_GLYPH_MESH_CAP;
    uint64_t oldest_tick = UINT64_MAX;
    LnvR2dGlyphMeshEntry_ *me;
    LnvPathData path;
    LnvMat3 m_local;
    LnvR2dTessMesh_ mesh;
    LnvResult res;

    *out_skipped = false;
    mk.face_id = face_id;
    mk.glyph_id = glyph_id;
    mk.size_px_q4 = r2d_glyph_size_q4_(run->size * eff_scale);
    mk.synthesis = run->synthesis;
    h = r2d_glyph_mesh_hash(&mk);

    /* Lookup in bounded 256-entry LRU cache. */
    for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
        me = &gc->meshes[i];
        if (me->occupied && me->hash == h && r2d_glyph_mesh_eq(&me->key, &mk)) {
            me->lru_tick = ++gc->mesh_lru_tick;
            if (me->bad) {
                *out_skipped = true;
                return LNV_OK;
            }
            if (!me->blank && me->tri_count > 0u) {
                mesh.verts = me->verts;
                mesh.tri_count = me->tri_count;
                mesh.min_px = me->min_px;
                mesh.min_py = me->min_py;
                mesh.max_px = me->max_px;
                mesh.max_py = me->max_py;
                lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, pen_px_x, pen_px_y, run->color);
            }
            return LNV_OK;
        }
        if (!me->occupied) {
            if (slot == LNV_R2D_GLYPH_MESH_CAP || gc->meshes[slot].occupied) {
                slot = i;
            }
        } else if (slot == LNV_R2D_GLYPH_MESH_CAP || (gc->meshes[slot].occupied && me->lru_tick < oldest_tick)) {
            oldest_tick = me->lru_tick;
            slot = i;
        }
    }

    res = lnv_text_glyph_outline(engine, run->face, glyph_id, run->size, run->synthesis, &path);
    if (res == LNV_ERR_INVALID_DATA) {
        /* Bad outline soft failure (PR #71 follow-up): warn once per face and cache a blank mesh entry
         * so subsequent frames skip without re-querying FreeType. */
        r2d_glyph_warn_bad_face_once(c->r2d, gc, face_id, run->face, glyph_id, res);
        me = &gc->meshes[slot];
        r2d_glyph_mesh_free_slot(c->r2d, gc, me);
        me->key = mk;
        me->hash = h;
        me->lru_tick = ++gc->mesh_lru_tick;
        me->occupied = true;
        me->blank = true;
        me->bad = true;
        *out_skipped = true;
        return LNV_OK;
    }
    if (res != LNV_OK) return res;

    if (path.verb_count == 0u || path.point_count == 0u) {
        me = &gc->meshes[slot];
        r2d_glyph_mesh_free_slot(c->r2d, gc, me);
        me->key = mk;
        me->hash = h;
        me->lru_tick = ++gc->mesh_lru_tick;
        me->occupied = true;
        me->blank = true;
        return LNV_OK;
    }

    m_local = lnv_mat3_identity();
    m_local.m[0] = eff_scale;
    m_local.m[4] = eff_scale;
    res = lnv_r2d_path_tessellate_fill_(&c->r2d->frame_arena, &path, LNV_FILL_NONZERO, &m_local, true, &mesh);
    if (res != LNV_OK) return res;

    if (mesh.tri_count == 0u) {
        me = &gc->meshes[slot];
        r2d_glyph_mesh_free_slot(c->r2d, gc, me);
        me->key = mk;
        me->hash = h;
        me->lru_tick = ++gc->mesh_lru_tick;
        me->occupied = true;
        me->blank = true;
        return LNV_OK;
    }

    {
        uint32_t vcount = mesh.tri_count * 3u;
        size_t need_bytes = 0u;
        bool overflow = (mesh.tri_count > UINT32_MAX / 3u) ||
                        lnv_mul_overflow_size((size_t)vcount, sizeof(LnvR2dTessVert_), &need_bytes);

        /* Oversized single mesh (> 1/8 of cache budget): emit directly without caching or evicting. */
        if (overflow || need_bytes > LNV_R2D_GLYPH_MESH_MAX_SINGLE_BYTES) {
            lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, pen_px_x, pen_px_y, run->color);
            return LNV_OK;
        }

        me = &gc->meshes[slot];
        /* Release old buffer on replaced slot when size no longer fits well so mesh_bytes stays accurate. */
        if (me->verts != NULL && (me->vert_cap < vcount || me->vert_cap > vcount * 2u)) {
            r2d_glyph_mesh_free_slot(c->r2d, gc, me);
        }

        /* Enforce total byte budget by evicting oldest LRU cached meshes. */
        {
            size_t add_bytes = (me->verts == NULL) ? need_bytes : 0u;
            while (gc->mesh_bytes + add_bytes > LNV_R2D_GLYPH_MESH_BUDGET_BYTES) {
                uint32_t ev = LNV_R2D_GLYPH_MESH_CAP;
                uint64_t ev_tick = UINT64_MAX;
                for (i = 0u; i < LNV_R2D_GLYPH_MESH_CAP; ++i) {
                    if (i == slot) continue;
                    if (gc->meshes[i].verts != NULL && gc->meshes[i].lru_tick < ev_tick) {
                        ev_tick = gc->meshes[i].lru_tick;
                        ev = i;
                    }
                }
                if (ev == LNV_R2D_GLYPH_MESH_CAP) break;
                r2d_glyph_mesh_free_slot(c->r2d, gc, &gc->meshes[ev]);
            }
        }

        if (me->verts == NULL) {
            LnvR2dTessVert_ *nv = (LnvR2dTessVert_ *)lnv_alloc(c->r2d->alloc, need_bytes,
                                                               LNV_R2D_ALIGNOF(LnvR2dTessVert_));
            if (nv == NULL) {
                /* Fall back to direct draw on OOM without leaving a corrupted cache slot. */
                lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, pen_px_x, pen_px_y, run->color);
                return LNV_OK;
            }
            me->verts = nv;
            me->vert_cap = vcount;
            gc->mesh_bytes += need_bytes;
        }
        memcpy(me->verts, mesh.verts, need_bytes);
        me->key = mk;
        me->hash = h;
        me->lru_tick = ++gc->mesh_lru_tick;
        me->occupied = true;
        me->tri_count = mesh.tri_count;
        me->min_px = mesh.min_px;
        me->min_py = mesh.min_py;
        me->max_px = mesh.max_px;
        me->max_py = mesh.max_py;
        me->blank = false;
    }

    lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, pen_px_x, pen_px_y, run->color);
    return LNV_OK;
}

/* ---- Core glyph run rasterize & draw --------------------------------------------------------- */

void lnv_r2d_draw_glyphs_(LnvCanvas *c, LnvTextEngine *engine, const LnvGlyphRun *run, LnvVec2 origin, const LnvR2dGlyphHow_ *how)
{
    LnvRender2D *r = c->r2d;
    const bool outlines = how != NULL && how->spread > 0.0f;
    LnvR2dGlyphCache_ *gc;
    LnvMat3 mp;
    bool axis_pos, uniform_pos;
    float eff_scale, size_px, inv_page, inv_cs;
    uint32_t face_id, i;
    LnvGlyphHinting hinting;

    bool face_has_color;

    if (run->glyph_count == 0u) return;
    if (run->face == NULL || run->glyphs == NULL || run->positions == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_glyph_run: NULL run face/glyphs/positions");
        return;
    }
    if (!isfinite(run->size) || run->size <= 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_glyph_run: run->size must be finite and > 0");
        return;
    }

    gc = r2d_glyph_ensure_cache(r);
    if (gc == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "lnv_canvas_draw_glyph_run: out of memory creating glyph cache");
        return;
    }

    face_id = lnv_font_face_id(run->face);
    if (face_id == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_glyph_run: invalid font face");
        return;
    }
    face_has_color = lnv_font_face_has_color(run->face);

    mp = lnv_r2d_canvas_phys_transform_(c);
    axis_pos = lnv_r2d_canvas_is_axis_aligned_positive_(&c->transform);
    uniform_pos = axis_pos && fabsf(mp.m[0] - mp.m[4]) <= 1e-4f * (mp.m[0] > 1.0f ? mp.m[0] : 1.0f);
    eff_scale = uniform_pos ? mp.m[4] : c->content_scale;
    inv_cs = 1.0f / c->content_scale;
    if (how != NULL && how->scale > 0.0f) {
        uniform_pos = false;
        eff_scale = how->scale;
        inv_cs = 1.0f / how->scale;
    }
    size_px = run->size * eff_scale;
    hinting = face_has_color || outlines || (how != NULL && how->scale > 0.0f) ? LNV_GLYPH_HINTING_NONE
                             : ((c->content_scale < 1.5f) ? LNV_GLYPH_HINTING_LIGHT : LNV_GLYPH_HINTING_NONE);
    inv_page = 1.0f / (float)r->atlas_page_size;

    for (i = 0u; i < run->glyph_count; ++i) {
        uint32_t gid = run->glyphs[i];
        LnvVec2 pos = run->positions[i];
        LnvVec2 pen_dip;
        LnvResult res;

        if (!isfinite(pos.x) || !isfinite(pos.y)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_glyph_run: non-finite glyph position");
            return;
        }
        pen_dip.x = origin.x + pos.x;
        pen_dip.y = origin.y + pos.y;

        if (outlines && how->spread * eff_scale < 0.0625f) return;   /* less than half of the thinnest one there is */
        if (outlines && (size_px > LNV_R2D_OUTLINE_LARGE_PX || how->spread * eff_scale > LNV_R2D_OUTLINE_WIDE_PX)) {
            res = how->path(c, engine, run, i, origin, how->spread);
            if (res != LNV_OK) lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: outline of a large glyph failed");
            if (c->error != LNV_OK) return;
            r->pass_glyph_paths++;
            continue;
        }

        /* Large grayscale glyphs (> 96 physical px): extract outline and fill as vector path (RFC-0008 §8).
         * Color faces never use the outline path (always bitmap, scaled when > 512 px). */
        if (!face_has_color && !outlines && size_px > LNV_R2D_GLYPH_LARGE_PX) {
            bool skipped_bad = false;
            if (uniform_pos) {
                float pen_px_x = mp.m[6] + pen_dip.x * mp.m[0];
                float pen_px_y = r2d_glyph_row_(mp.m[7] + pen_dip.y * mp.m[4]);
                res = r2d_glyph_draw_outline_cached(c, gc, engine, run, gid, face_id, eff_scale, pen_px_x, pen_px_y,
                                                    &skipped_bad);
            } else {
                LnvR2dGlyphMeshKey_ mk;
                uint64_t mh;
                mk.face_id = face_id;
                mk.glyph_id = gid;
                mk.size_px_q4 = r2d_glyph_size_q4_(run->size * eff_scale);
                mk.synthesis = run->synthesis;
                mh = r2d_glyph_mesh_hash(&mk);
                if (r2d_glyph_mesh_cache_is_bad(gc, &mk, mh)) {
                    skipped_bad = true;
                    res = LNV_OK;
                } else {
                    res = r2d_glyph_draw_outline_direct(c, engine, run, gid, pen_dip, &mp);
                    if (res == LNV_ERR_INVALID_DATA) {
                        r2d_glyph_warn_bad_face_once(r, gc, face_id, run->face, gid, res);
                        r2d_glyph_mesh_cache_store_bad(r, gc, &mk, mh);
                        skipped_bad = true;
                        res = LNV_OK;
                    }
                }
            }
            if (res == LNV_OK) {
                if (!skipped_bad) r->pass_glyph_paths++;
                if (c->error != LNV_OK) return;
                continue;
            }
            if (res != LNV_ERR_NOT_FOUND) {
                lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: large glyph outline failed");
                return;
            }
            /* LNV_ERR_NOT_FOUND (bitmap-only glyph): fall through to atlas rasterization. */
        }

        /* Bitmap glyph cache path (A8 or RGBA8). */
        {
            LnvR2dGlyphKey_ base_key, active_key;
            uint64_t base_hash, active_hash;
            LnvR2dGlyphEntry_ *entry;
            float int_x = 0.0f, int_y = 0.0f;
            uint8_t sub_x = 0u;
            float raster_size_px = size_px > LNV_TEXT_MAX_RASTER_PX ? LNV_TEXT_MAX_RASTER_PX : size_px;
            float upscale = (size_px > LNV_TEXT_MAX_RASTER_PX) ? (size_px / LNV_TEXT_MAX_RASTER_PX) : 1.0f;
            uint32_t q4_size = (uint32_t)floorf(raster_size_px * 4.0f + 0.5f);
            bool need_raster = false;
            bool known_uses_fg = false;
            if (q4_size == 0u) q4_size = 1u;

            if (uniform_pos) {
                float phys_x = mp.m[6] + pen_dip.x * mp.m[0];
                float phys_y = mp.m[7] + pen_dip.y * mp.m[4];
                if (face_has_color) {
                    /* RFC-0008 §8: color glyph x rounds to physical pixel, subpixel_x = 0. */
                    sub_x = 0u;
                    int_x = floorf(phys_x + 0.5f);
                } else {
                    double q4d = floor((double)phys_x * 4.0 + 0.5);
                    if (isfinite(q4d) && q4d >= -4.5e15 && q4d <= 4.5e15) {
                        int64_t q4x = (int64_t)q4d;
                        sub_x = (uint8_t)(q4x & 3);
                        int_x = (float)((q4x - (int64_t)sub_x) / 4);
                    } else {
                        sub_x = 0u;
                        int_x = floorf(phys_x + 0.5f);
                    }
                }
                int_y = r2d_glyph_row_(phys_y);
            } else {
                sub_x = 0u;
            }

            memset(&base_key, 0, sizeof(base_key));
            base_key.face_id = face_id;
            base_key.glyph_id = gid;
            base_key.size_px_q4 = q4_size;
            base_key.subpixel_x = sub_x;
            base_key.mode = (uint8_t)(face_has_color ? LNV_GLYPH_RASTER_COLOR : LNV_GLYPH_RASTER_GRAY);
            base_key.hinting = (uint8_t)hinting;
            base_key.synthesis = (uint8_t)run->synthesis;
            if (outlines) base_key.spread_q8 = (uint16_t)floorf(how->spread * eff_scale * 8.0f + 0.5f);
            base_hash = r2d_glyph_hash_key(&base_key);

            active_key = base_key;
            active_hash = base_hash;

            /* Step 1: look up colorless key. */
            entry = r2d_glyph_cache_find(gc, &base_key, base_hash);
            if (entry != NULL && (entry->flags & LNV_R2D_GE_USES_FG) != 0u) {
                /* Step 2 (RFC-0008 §8): glyph depends on foreground color; look up colored key. */
                known_uses_fg = true;
                active_key.has_fg = 1u;
                active_key.fg_rgba = r2d_glyph_pack_fg_rgb(run->color);
                active_hash = r2d_glyph_hash_key(&active_key);
                entry = r2d_glyph_cache_find(gc, &active_key, active_hash);
            }

            if (entry != NULL) {
                r->pass_glyph_hits++;
                if ((entry->flags & LNV_R2D_GE_BLANK) != 0u) continue;
                lnv_r2d_atlas_touch_glyph_page_(
                    r, (entry->flags & LNV_R2D_GE_RGBA8) != 0u ? LNV_R2D_ATLAS_FMT_RGBA8 : LNV_R2D_ATLAS_FMT_A8,
                    entry->array_idx, entry->layer_idx);
            } else {
                need_raster = true;
            }

            if (need_raster) {
                LnvGlyphRasterDesc rdesc;
                LnvGlyphBitmap bm;
                LnvR2dGlyphEntry_ ne;
                LnvArenaMark before = lnv_arena_mark(&r->frame_arena);
                uint32_t fmt_idx;
                bool uses_fg;

                rdesc = lnv_glyph_raster_desc_default();
                rdesc.size_px = (float)q4_size * 0.25f;
                rdesc.subpixel_x = (uint32_t)sub_x;
                rdesc.synthesis = run->synthesis;
                rdesc.mode = face_has_color ? LNV_GLYPH_RASTER_COLOR : LNV_GLYPH_RASTER_GRAY;
                rdesc.hinting = hinting;
                rdesc.foreground = lnv_color8(run->color.r, run->color.g, run->color.b, 255u);
                rdesc.palette = 0u;

                res = outlines ? how->picture(r, engine, run, gid, rdesc.size_px, 0.25f * (float)sub_x, 0.125f * (float)base_key.spread_q8, &bm)
                               : lnv_text_rasterize_glyph(engine, run->face, gid, &rdesc, &bm);
                /* Bad color glyph fallback (RFC-0008 §8): INVALID_DATA or LIMIT_EXCEEDED -> retry GRAY
                 * and cache under the COLOR key so subsequent frames do not retry. */
                if (rdesc.mode == LNV_GLYPH_RASTER_COLOR &&
                    (res == LNV_ERR_INVALID_DATA || res == LNV_ERR_LIMIT_EXCEEDED)) {
                    rdesc.mode = LNV_GLYPH_RASTER_GRAY;
                    res = lnv_text_rasterize_glyph(engine, run->face, gid, &rdesc, &bm);
                }
                if (res == LNV_ERR_INVALID_DATA) {
                    /* Bad glyph soft failure: cache blank entry, warn once per face, keep canvas healthy. */
                    r2d_glyph_warn_bad_face_once(r, gc, face_id, run->face, gid, res);
                    memset(&ne, 0, sizeof(ne));
                    ne.key = active_key;
                    ne.hash = active_hash;
                    ne.flags = LNV_R2D_GE_OCCUPIED | LNV_R2D_GE_BLANK;
                    res = r2d_glyph_cache_insert(r, gc, &ne);
                    if (res != LNV_OK) {
                        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: glyph cache out of memory");
                        return;
                    }
                    r->pass_glyph_misses++;
                    continue;
                }
                if (res != LNV_OK) {
                    lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: glyph rasterization failed");
                    return;
                }

                uses_fg = known_uses_fg || ((bm.flags & LNV_GLYPH_BITMAP_USES_FOREGROUND) != 0u);
                if (uses_fg && !known_uses_fg) {
                    /* Insert USES_FG sentinel under the colorless key and store pixels under colored key. */
                    LnvR2dGlyphEntry_ sentinel;
                    memset(&sentinel, 0, sizeof(sentinel));
                    sentinel.key = base_key;
                    sentinel.hash = base_hash;
                    sentinel.flags = LNV_R2D_GE_OCCUPIED | LNV_R2D_GE_USES_FG;
                    res = r2d_glyph_cache_insert(r, gc, &sentinel);
                    if (res != LNV_OK) {
                        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: glyph cache out of memory");
                        return;
                    }
                    active_key = base_key;
                    active_key.has_fg = 1u;
                    active_key.fg_rgba = r2d_glyph_pack_fg_rgb(run->color);
                    active_hash = r2d_glyph_hash_key(&active_key);
                }

                fmt_idx = (bm.format == LNV_GLYPH_BITMAP_RGBA8_PREMUL) ? LNV_R2D_ATLAS_FMT_RGBA8
                                                                        : LNV_R2D_ATLAS_FMT_A8;

                memset(&ne, 0, sizeof(ne));
                ne.key = active_key;
                ne.hash = active_hash;
                ne.left = bm.left;
                ne.top = bm.top;
                ne.flags = (uint8_t)(LNV_R2D_GE_OCCUPIED |
                                     (fmt_idx == LNV_R2D_ATLAS_FMT_RGBA8 ? LNV_R2D_GE_RGBA8 : 0u));

                if (bm.width == 0u || bm.height == 0u) {
                    ne.flags |= LNV_R2D_GE_BLANK;
                    res = r2d_glyph_cache_insert(r, gc, &ne);
                    if (res != LNV_OK) {
                        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: glyph cache out of memory");
                        return;
                    }
                    r->pass_glyph_misses++;
                    continue;
                }

                if (bm.width + 2u > r->atlas_page_size || bm.height + 2u > r->atlas_page_size) {
                    /* Oversized A8 bitmap glyph: fall back to outline path without failing the frame. */
                    if (fmt_idx == LNV_R2D_ATLAS_FMT_A8) {
                        res = outlines ? how->path(c, engine, run, i, origin, how->spread)
                                       : r2d_glyph_draw_outline_direct(c, engine, run, gid, pen_dip, &mp);
                        if (res == LNV_OK) {
                            r->pass_glyph_paths++;
                            continue;
                        }
                    }
                    lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED,
                                         "lnv_canvas_draw_glyph_run: glyph %ux%u exceeds atlas page %u",
                                         (unsigned)bm.width, (unsigned)bm.height, (unsigned)r->atlas_page_size);
                    return;
                }

                {
                    uint8_t arr_idx = 0u, ev_arr = 0u;
                    uint16_t layer_idx = 0u, sx = 0u, sy = 0u, ev_layer = 0u;
                    uint32_t page_gen = 0u;
                    bool evicted = false;
                    res = lnv_r2d_atlas_alloc_glyph_slot_(r, fmt_idx, (uint16_t)(bm.width + 2u),
                                                          (uint16_t)(bm.height + 2u), &arr_idx, &layer_idx,
                                                          &sx, &sy, &page_gen, &evicted, &ev_arr, &ev_layer);
                    if (evicted) {
                        r2d_glyph_cache_evict_page(r, gc, fmt_idx, ev_arr, ev_layer);
                        /* Re-insert USES_FG sentinel if RGBA8 eviction cleared it during this miss. */
                        if (uses_fg && fmt_idx == LNV_R2D_ATLAS_FMT_RGBA8) {
                            LnvR2dGlyphEntry_ sentinel;
                            memset(&sentinel, 0, sizeof(sentinel));
                            sentinel.key = base_key;
                            sentinel.hash = base_hash;
                            sentinel.flags = LNV_R2D_GE_OCCUPIED | LNV_R2D_GE_USES_FG;
                            (void)r2d_glyph_cache_insert(r, gc, &sentinel);
                        }
                    }
                    if (res == LNV_ERR_LIMIT_EXCEEDED) {
                        /* All glyph pages are pinned in current frame / in-flight and no unused layers remain:
                         * A8 falls back to direct outline path; RGBA8 (or bitmap-only A8) skips the glyph and
                         * logs at most one warning per frame without failing the canvas. */
                        if (fmt_idx == LNV_R2D_ATLAS_FMT_A8) {
                            LnvResult ores;
                            if (outlines) lnv_arena_rewind(&r->frame_arena, before);   /* the picture is of no use */
                            ores = outlines ? how->path(c, engine, run, i, origin, how->spread)
                                                      : r2d_glyph_draw_outline_direct(c, engine, run, gid, pen_dip, &mp);
                            if (ores == LNV_OK) {
                                r->pass_glyph_paths++;
                                if (c->error != LNV_OK) return;
                                continue;
                            }
                            if (ores != LNV_ERR_NOT_FOUND && ores != LNV_ERR_INVALID_DATA) {
                                lnv_r2d_canvas_fail_(c, ores, "lnv_canvas_draw_glyph_run: A8 outline fallback failed");
                                return;
                            }
                        }
                        {
                            uint64_t frame_id = lnv_gpu_current_frame(r->device);
                            uint64_t stamp = (frame_id != 0u) ? frame_id : r->pass_seq;
                            if (gc->atlas_full_warn_frame != stamp) {
                                gc->atlas_full_warn_frame = stamp;
                                if (r->ctx != NULL) {
                                    lnv_log_write(lnv_context_log_sink(r->ctx), LNV_LOG_WARN, "render2d", __FILE__,
                                                  __LINE__,
                                                  "lnv_canvas_draw_glyph_run: %s glyph atlas full; skipping uncached "
                                                  "glyphs for this frame",
                                                  fmt_idx == LNV_R2D_ATLAS_FMT_RGBA8 ? "RGBA8" : "A8");
                                }
                            }
                        }
                        continue;
                    }
                    if (res != LNV_OK) {
                        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: atlas slot allocation failed");
                        return;
                    }
                    lnv_r2d_atlas_write_glyph_pixels_(r, fmt_idx, arr_idx, layer_idx, sx, sy,
                                                      bm.width, bm.height, bm.pixels, bm.pitch);
                    if (outlines) lnv_arena_rewind(&r->frame_arena, before);
                    ne.w = (uint16_t)bm.width;
                    ne.h = (uint16_t)bm.height;
                    ne.atlas_x = sx;
                    ne.atlas_y = sy;
                    ne.array_idx = arr_idx;
                    ne.layer_idx = layer_idx;
                    ne.page_gen = page_gen;
                    res = r2d_glyph_cache_insert(r, gc, &ne);
                    if (res != LNV_OK) {
                        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_glyph_run: glyph cache out of memory");
                        return;
                    }
                    r->pass_glyph_misses++;
                    entry = r2d_glyph_cache_find(gc, &active_key, active_hash);
                    if (entry == NULL) continue;
                }
            }

            /* Emit A8 or RGBA8 textured quad for the cached glyph (with > 512 px bilinear upscale). */
            {
                bool is_rgba = (entry->flags & LNV_R2D_GE_RGBA8) != 0u;
                float bx = (float)entry->atlas_x + 1.0f;
                float by = (float)entry->atlas_y + 1.0f;
                float u0 = bx * inv_page;
                float v0 = by * inv_page;
                float u1 = (bx + (float)entry->w) * inv_page;
                float v1 = (by + (float)entry->h) * inv_page;
                if (uniform_pos) {
                    float gx = int_x + (float)entry->left * upscale;
                    float gy = int_y - (float)entry->top * upscale;
                    float gw = (float)entry->w * upscale;
                    float gh = (float)entry->h * upscale;
                    float saved_op = c->opacity;
                    if (size_px < 0.25f) {
                        /* q4_size was clamped up to 0.25 px; attenuate coverage by the area ratio (KI-2242).
                         * Safe from double-attenuation: emit_glyph_quad_phys_ does not call r2d_thin_scale. */
                        float ratio = size_px > 0.0f ? (size_px * 4.0f) : 0.0f;
                        c->opacity *= ratio * ratio;
                    }
                    if (c->opacity > 0.0f) {
                        lnv_r2d_canvas_emit_glyph_quad_phys_(c, gx, gy, gw, gh, u0, v0, u1, v1,
                                                             entry->array_idx, entry->layer_idx, is_rgba, run->color);
                    }
                    c->opacity = saved_op;
                } else {
                    LnvRect dst_dip;
                    float dip_scale = inv_cs * upscale;
                    dst_dip.x = pen_dip.x + (float)entry->left * dip_scale;
                    dst_dip.y = pen_dip.y - (float)entry->top * dip_scale;
                    dst_dip.w = (float)entry->w * dip_scale;
                    dst_dip.h = (float)entry->h * dip_scale;
                    lnv_r2d_canvas_emit_glyph_quad_dip_(c, dst_dip, u0, v0, u1, v1,
                                                        entry->array_idx, entry->layer_idx, is_rgba, run->color);
                }
                if (c->error != LNV_OK) return;
            }
        }
    }
}

/* ---- Public Render2D + Text API (RFC-0008 §8) ------------------------------------------------ */

void lnv_canvas_draw_glyph_run(LnvCanvas *canvas, LnvTextEngine *engine, const LnvGlyphRun *run, LnvVec2 origin)
{
    if (!lnv_r2d_canvas_usable_(canvas)) return;
    if (engine == NULL || run == NULL) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_glyph_run: NULL engine or run");
        return;
    }
    if (!isfinite(origin.x) || !isfinite(origin.y)) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_glyph_run: non-finite origin");
        return;
    }
    if (lnv_text_engine_context(engine) != canvas->r2d->ctx) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_canvas_draw_glyph_run: text engine belongs to a different LnvContext");
        return;
    }
    lnv_r2d_draw_glyphs_(canvas, engine, run, origin, NULL);
}

bool lnv_r2d_check_text_layout_(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, const char *fn_name,
                                LnvTextEngine **out_engine)
{
    LnvTextEngine *engine;

    if (!lnv_r2d_canvas_usable_(canvas)) return false;
    if (layout == NULL) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "%s: layout is NULL", fn_name);
        return false;
    }
    if (!isfinite(origin.x) || !isfinite(origin.y)) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite origin", fn_name);
        return false;
    }
    engine = lnv_text_layout_engine(layout);
    if (engine == NULL || lnv_text_engine_context(engine) != canvas->r2d->ctx) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT,
                             "%s: layout engine belongs to a different LnvContext", fn_name);
        return false;
    }
    if (out_engine != NULL) *out_engine = engine;
    return true;
}

static float r2d_wave_norm_zero_(float v) { return v == 0.0f ? 0.0f : v; }

static void r2d_wave_stamp_tess_(LnvR2dPathVertex_ *dst, const LnvR2dPathVertex_ *tmpl,
                                 const LnvR2dTessVert_ *src, uint32_t count)
{
    uint32_t i;
    const LnvR2dPathVertex_ t = *tmpl;
    for (i = 0u; i < count; ++i) {
        LnvR2dPathVertex_ *d = &dst[i];
        *d = t;
        d->pos[0] = src[i].px;
        d->pos[1] = src[i].py;
        d->paint1[2] = src[i].cov;
    }
}

static void r2d_wave_stamp_cached_(LnvR2dPathVertex_ *dst, const LnvR2dPathVertex_ *tmpl,
                                   const LnvR2dWaveVert_ *src, uint32_t count,
                                   float ox, float oy)
{
    uint32_t i;
    const LnvR2dPathVertex_ t = *tmpl;
    for (i = 0u; i < count; ++i) {
        LnvR2dPathVertex_ *d = &dst[i];
        *d = t;
        d->pos[0] = src[i].px + ox;
        d->pos[1] = src[i].py + oy;
        d->paint1[2] = src[i].cov;
    }
}

static bool r2d_draw_wavy_cached_(LnvCanvas *canvas, double rx0, double rx1, double phase0,
                                  double step, float t_draw, float ym, const LnvPaint *paint)
{
    LnvRender2D *r = canvas->r2d;
    LnvR2dGlyphCache_ *gc;
    LnvMat3 mp, mp_lin;
    float km[4];
    uint32_t i, best_slot = 0u;
    uint64_t best_lru = UINT64_MAX;
    LnvR2dWavePeriod_ *wp = NULL;
    LnvArenaMark mark;
    LnvR2dTessMesh_ ends;
    LnvR2dWaveMid_ mid;
    uint64_t total_v64;
    uint32_t total_v, ends_v, first = 0u;
    LnvResult res;

    if (canvas->scissor_empty || canvas->opacity <= 0.0f) return true;
    gc = r2d_glyph_ensure_cache(r);
    if (gc == NULL) return false;

    mp = lnv_r2d_canvas_phys_transform_(canvas);
    km[0] = r2d_wave_norm_zero_(mp.m[0]);
    km[1] = r2d_wave_norm_zero_(mp.m[1]);
    km[2] = r2d_wave_norm_zero_(mp.m[3]);
    km[3] = r2d_wave_norm_zero_(mp.m[4]);

    for (i = 0u; i < LNV_R2D_WAVE_CACHE_CAP; ++i) {
        LnvR2dWaveEntry_ *e = &gc->waves[i];
        if (e->period != NULL && e->step == step && e->amp == t_draw && e->width == t_draw &&
            e->m[0] == km[0] && e->m[1] == km[1] && e->m[2] == km[2] && e->m[3] == km[3]) {
            e->lru_tick = ++gc->wave_lru_tick;
            gc->wave_hits++;
            wp = e->period;
            break;
        }
        if (e->period == NULL) {
            best_slot = i;
            best_lru = 0u;
        } else if (e->lru_tick < best_lru) {
            best_lru = e->lru_tick;
            best_slot = i;
        }
    }

    if (wp == NULL) {
        LnvR2dWaveEntry_ *slot = &gc->waves[best_slot];
        memset(&mp_lin, 0, sizeof(mp_lin));
        mp_lin.m[0] = km[0];
        mp_lin.m[1] = km[1];
        mp_lin.m[3] = km[2];
        mp_lin.m[4] = km[3];
        mp_lin.m[8] = 1.0f;
        res = lnv_r2d_wave_period_build_(r->alloc, &r->frame_arena, step, t_draw, t_draw, &mp_lin, &wp);
        if (res != LNV_OK) return false;
        if (slot->period != NULL) lnv_r2d_wave_period_free_(r->alloc, slot->period);
        slot->step = step;
        slot->amp = t_draw;
        slot->width = t_draw;
        memcpy(slot->m, km, sizeof(km));
        slot->lru_tick = ++gc->wave_lru_tick;
        slot->period = wp;
        gc->wave_builds++;
    }

    mark = lnv_arena_mark(&r->frame_arena);
    res = lnv_r2d_wave_emit_span_(&r->frame_arena, wp, rx0, rx1, phase0, (double)ym, &mp, &ends, &mid);
    if (res != LNV_OK) {
        lnv_arena_rewind(&r->frame_arena, mark);
        if (res == LNV_ERR_OUT_OF_MEMORY) {
            lnv_r2d_canvas_fail_(canvas, res, "text decorations: out of memory");
            return true;
        }
        return false;
    }

    ends_v = ends.tri_count * 3u;
    total_v64 = (uint64_t)ends_v + (uint64_t)mid.head_count +
                (uint64_t)mid.full_count * (uint64_t)mid.period_verts + (uint64_t)mid.tail_count;
    if (total_v64 > (uint64_t)LNV_R2D_MAX_PATH_TRIS * 3u) {
        lnv_arena_rewind(&r->frame_arena, mark);
        return false;
    }
    total_v = (uint32_t)total_v64;
    if (total_v > 0u) {
        LnvR2dPathVertex_ tmpl;
        LnvR2dPathVertex_ *dst;
        uint32_t off = 0u, fi;
        const uint32_t max_item_v = (1u << 18) * 3u;

        res = lnv_r2d_push_path_verts_(r, NULL, total_v, &first);
        if (res != LNV_OK) {
            lnv_arena_rewind(&r->frame_arena, mark);
            lnv_r2d_canvas_fail_(canvas, res, "text decorations: out of memory");
            return true;
        }

        memset(&tmpl, 0, sizeof(tmpl));
        lnv_r2d_paint_color_(canvas, paint, LNV_R2D_PAINT_ITSELF_, canvas->opacity, tmpl.paint0);
        tmpl.paint1[1] = canvas->opacity;
        tmpl.paint1[3] = (float)canvas->clip_index;

        dst = r->path_verts + first;
        if (ends_v > 0u) {
            r2d_wave_stamp_tess_(dst, &tmpl, ends.verts, ends_v);
            dst += ends_v;
        }
        if (mid.head_count > 0u) {
            r2d_wave_stamp_cached_(dst, &tmpl, &mid.verts[mid.head_off], mid.head_count, mid.head_ox, mid.head_oy);
            dst += mid.head_count;
        }
        if (mid.full_count > 0u) {
            double cx = mid.full_ox;
            double cy = mid.full_oy;
            for (fi = 0u; fi < mid.full_count; ++fi) {
                r2d_wave_stamp_cached_(dst, &tmpl, mid.verts, mid.period_verts, (float)cx, (float)cy);
                dst += mid.period_verts;
                cx += mid.px_step_x;
                cy += mid.px_step_y;
            }
        }
        if (mid.tail_count > 0u) {
            r2d_wave_stamp_cached_(dst, &tmpl, mid.verts, mid.tail_count, mid.tail_ox, mid.tail_oy);
        }

        if (canvas->has_mask_clip) canvas->mask_used = true;
        while (off < total_v && canvas->error == LNV_OK) {
            LnvR2dDrawItem_ item;
            uint32_t take = total_v - off;
            if (take > max_item_v) take = max_item_v;
            memset(&item, 0, sizeof(item));
            item.draw_kind = LNV_R2D_DRAW_PATH;
            item.blend = canvas->blend;
            memcpy(item.scissor, canvas->scissor, sizeof(item.scissor));
            item.clip_chunk = canvas->clip_chunk;
            item.pass_idx = canvas->current_pass;
            item.mask_tex_id = canvas->has_mask_clip ? canvas->mask_tex_id : 0u;
            item.path_vtx_first = first + off;
            item.path_vtx_count = take;
            res = lnv_r2d_push_item_(r, &item);
            if (res != LNV_OK) {
                lnv_r2d_canvas_fail_(canvas, res, "text decorations: out of memory");
                break;
            }
            off += take;
        }
    }
    lnv_arena_rewind(&r->frame_arena, mark);
    return true;
}

void lnv_r2d_draw_decoration_one_(LnvCanvas *canvas, const LnvTextDecorationRect *dec_in,
                                  LnvRect r, double line_left, LnvColor8 c8, float min_h)
{
    const LnvTextDecorationRect dec = *dec_in;
    const LnvPaint paint = lnv_r2d_ink_(canvas, c8);
    float t_raw, t_draw;

    if (!isfinite(r.x) || !isfinite(r.y) || !isfinite(r.w) || !isfinite(r.h) ||
        r.w <= 0.0f || r.h <= 0.0f) return;

    t_raw = (dec.thickness > 0.0f && isfinite(dec.thickness)) ? dec.thickness : r.h;
    t_draw = (t_raw < min_h) ? min_h : t_raw;
    if (dec.style == LNV_TEXT_DECORATION_DOUBLE) {
        float y_top = r.y, y_bot;
        if (r.h >= 3.0f * t_draw - 1e-4f) {
            y_bot = r.y + r.h - t_draw;
        } else {
            float ym = r.y + 0.5f * r.h;
            y_top = ym - 1.5f * t_draw;
            y_bot = ym + 0.5f * t_draw;
        }
        lnv_canvas_fill_rect(canvas, lnv_rect(r.x, y_top, r.w, t_draw), &paint);
        if (canvas->error != LNV_OK) return;
        lnv_canvas_fill_rect(canvas, lnv_rect(r.x, y_bot, r.w, t_draw), &paint);
        if (canvas->error != LNV_OK) return;
    } else if (dec.style == LNV_TEXT_DECORATION_DOTTED || dec.style == LNV_TEXT_DECORATION_DASHED ||
               dec.style == LNV_TEXT_DECORATION_WAVY) {
        bool is_wavy = (dec.style == LNV_TEXT_DECORATION_WAVY);
        bool is_dashed = (dec.style == LNV_TEXT_DECORATION_DASHED);
        double step = (double)t_draw * (is_wavy ? 3.0 : (is_dashed ? 5.0 : 2.0));
        double rx0 = (double)r.x, rx1 = (double)r.x + (double)r.w;
        double phase0 = line_left;
        double count_d = ceil((double)r.w / step);
        double on_len;
        int64_t k;
        uint32_t emitted = 0u, wave_n = 0u;
        size_t most = 0u;
        LnvVec2 *wave_pts = NULL;
        LnvPathVerb *wave_verbs = NULL;
        if (!isfinite(count_d) || count_d <= 0.0) return;
        if (count_d > (double)LNV_R2D_MAX_DOTTED_DOTS) {
            step = (double)r.w / (double)LNV_R2D_MAX_DOTTED_DOTS;
            phase0 = rx0;
        }
        on_len = is_wavy ? step : (step * (is_dashed ? 0.6 : 0.5));
        if (is_wavy && LNV_R2D_PAINT_KIND_(&paint) == LNV_PAINT_SOLID) {
            if (r2d_draw_wavy_cached_(canvas, rx0, rx1, phase0, step, t_draw, r.y + 0.5f * r.h, &paint)) {
                return;
            }
        }
        k = (int64_t)floor((rx0 - phase0) / step);
        if (phase0 + (double)k * step + on_len <= rx0 + 1e-9) k++;
        if (is_wavy) {
            /* One path for the whole line. lnv_canvas_stroke_curves could draw it as well, but it would bring its shaders into
             * every program that has text; stroking a path is there anyway, and goes into one batch with rectangles. */
            most = (count_d < (double)LNV_R2D_MAX_DOTTED_DOTS ? (size_t)count_d : (size_t)LNV_R2D_MAX_DOTTED_DOTS) + 2u;
            wave_pts = (LnvVec2 *)lnv_arena_alloc(&canvas->r2d->frame_arena, (3u * most + 1u) * sizeof(LnvVec2), LNV_R2D_ALIGNOF(LnvVec2));
            wave_verbs = (LnvPathVerb *)lnv_arena_alloc(&canvas->r2d->frame_arena, (most + 1u) * sizeof(LnvPathVerb), LNV_R2D_ALIGNOF(LnvPathVerb));
            if (wave_pts == NULL || wave_verbs == NULL) {
                lnv_r2d_canvas_fail_(canvas, LNV_ERR_OUT_OF_MEMORY, "text decorations: out of memory");
                return;
            }
        }
        while (emitted < LNV_R2D_MAX_DOTTED_DOTS) {
            double sx0 = phase0 + (double)k * step;
            double x0 = (sx0 > rx0) ? sx0 : rx0;
            double x1 = sx0 + on_len;
            if (sx0 >= rx1 - 1e-9) break;
            if (x1 > rx1) x1 = rx1;
            if (x1 > x0) {
                if (!is_wavy) {
                    lnv_canvas_fill_rect(canvas, lnv_rect((float)x0, r.y, (float)(x1 - x0), t_draw), &paint);
                    if (canvas->error != LNV_OK) return;
                } else if (wave_n < most) {
                    /* Smooth cubic Hermite half-wave: x is linear in u, y(u) = ya + dy*(3u^2 - 2u^3).
                     * Exact sub-interval [u0, u1] control points avoid any general 2D subdivision. */
                    float u0 = (float)((x0 - sx0) / step);
                    float u1 = (float)((x1 - sx0) / step);
                    float du = u1 - u0;
                    float ym = r.y + 0.5f * r.h;
                    float ya = ((k & 1) == 0) ? (ym - t_draw) : (ym + t_draw);
                    float dy = ((k & 1) == 0) ? (2.0f * t_draw) : (-2.0f * t_draw);
                    float xa = (float)x0, xb = (float)x1, dx = (xb - xa) * (1.0f / 3.0f);
                    float y0 = ya + dy * (u0 * u0 * (3.0f - 2.0f * u0));
                    float y3 = ya + dy * (u1 * u1 * (3.0f - 2.0f * u1));
                    LnvVec2 *w = &wave_pts[3u * wave_n];
                    if (wave_n == 0u) {
                        w[0] = lnv_vec2(xa, y0);
                        wave_verbs[0] = LNV_PATH_MOVE_TO;
                    }
                    w[1] = lnv_vec2(xa + dx, y0 + 2.0f * dy * u0 * (1.0f - u0) * du);
                    w[2] = lnv_vec2(xb - dx, y3 - 2.0f * dy * u1 * (1.0f - u1) * du);
                    w[3] = lnv_vec2(xb, y3);
                    wave_verbs[++wave_n] = LNV_PATH_CUBIC_TO;
                }
            }
            k++;
            emitted++;
        }
        if (wave_n > 0u) {
            LnvStroke stroke;
            LnvPathData wave;
            stroke.width = t_draw;
            stroke.align = LNV_STROKE_CENTER;
            stroke.cap = LNV_STROKE_CAP_BUTT;
            stroke.join = LNV_STROKE_JOIN_ROUND;
            stroke.miter_limit = 0.0f;
            wave.verbs = wave_verbs;
            wave.verb_count = wave_n + 1u;
            wave.points = wave_pts;
            wave.point_count = 3u * wave_n + 1u;
            lnv_canvas_stroke_path(canvas, &wave, &stroke, &paint);
            if (canvas->error != LNV_OK) return;
        }
    } else {
        if (r.h < min_h) r.h = min_h;
        lnv_canvas_fill_rect(canvas, r, &paint);
        if (canvas->error != LNV_OK) return;
    }
}

static void r2d_draw_decorations_internal(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, LnvColor8 color,
                                          float (*line_dx)(const void *user, uint32_t line), const void *user)
{
    uint32_t dec_count = lnv_text_layout_decoration_count(layout);
    uint32_t i;
    LnvMat3 mp;
    float scale_y, min_h;

    if (dec_count == 0u) return;
    mp = lnv_r2d_canvas_phys_transform_(canvas);
    scale_y = sqrtf(mp.m[3] * mp.m[3] + mp.m[4] * mp.m[4]);
    if (scale_y <= 1e-6f) return;
    min_h = 1.0f / scale_y;

    for (i = 0u; i < dec_count; ++i) {
        LnvTextDecorationRect dec;
        LnvColor8 c8;
        LnvRect r;
        float left = origin.x;
        double line_left;
        LnvTextLine ln;
        const uint32_t line = lnv_text_layout_decoration_line_(layout, i);

        if (!lnv_text_layout_decoration(layout, i, &dec)) continue;
        if (line_dx != NULL) left += line_dx(user, line);
        c8 = (color.a != 0u) ? color : dec.color;
        r = dec.rect;
        r.x += left;
        r.y += origin.y;
        line_left = lnv_text_layout_line(layout, line, &ln) ? (double)left + (double)ln.x : (double)r.x;
        lnv_r2d_draw_decoration_one_(canvas, &dec, r, line_left, c8, min_h);
        if (canvas->error != LNV_OK) return;
    }
}

void lnv_r2d_draw_text_decorations_(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, LnvColor8 color,
                                    float (*line_dx)(const void *user, uint32_t line), const void *user)
{
    if (!lnv_r2d_check_text_layout_(canvas, layout, origin, "lnv_canvas_draw_text_decorations", NULL)) return;
    r2d_draw_decorations_internal(canvas, layout, origin, color, line_dx, user);
}

void lnv_canvas_draw_text_decorations(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin,
                                      LnvColor8 color)
{
    lnv_r2d_draw_text_decorations_(canvas, layout, origin, color, NULL, NULL);
}

void lnv_r2d_wave_cache_stats_(const LnvRender2D *r, uint64_t *out_builds, uint64_t *out_hits)
{
    const LnvR2dGlyphCache_ *gc = (r != NULL) ? (const LnvR2dGlyphCache_ *)r->glyph_cache : NULL;
    if (out_builds != NULL) *out_builds = gc != NULL ? gc->wave_builds : 0u;
    if (out_hits != NULL) *out_hits = gc != NULL ? gc->wave_hits : 0u;
}

void lnv_canvas_draw_text_layout(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin)
{
    LnvTextEngine *engine = NULL;
    uint32_t run_count, i;

    if (!lnv_r2d_check_text_layout_(canvas, layout, origin, "lnv_canvas_draw_text_layout", &engine)) return;

    run_count = lnv_text_layout_run_count(layout);
    for (i = 0u; i < run_count; ++i) {
        LnvGlyphRun run;
        if (lnv_text_layout_run(layout, i, &run)) {
            lnv_r2d_draw_glyphs_(canvas, engine, &run, origin, NULL);
            if (canvas->error != LNV_OK) return;
        }
    }

    r2d_draw_decorations_internal(canvas, layout, origin, lnv_color8(0u, 0u, 0u, 0u), NULL, NULL);
}
