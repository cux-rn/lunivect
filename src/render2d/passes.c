/*
 * Lunivect Render2D - the textures behind layers, masks and filters: who reads which, where each pass goes, and putting that into what
 * was recorded (T6-REF-02).
 * SPDX-License-Identifier: MIT
 *
 * While a canvas is recorded a pass has a size and a number, but no texture: LNV_R2D_PASS_TEX_ stands for it, and coordinates are as
 * for a texture of its own. At the end lnv_r2d_plan_ says which passes are drawn side by side. A pass that has a texture for itself
 * keeps what was recorded; for one that shares, all who read it get other coordinates here. Those whose shader reads a texture in ways
 * that are not known here (filters and shaders of the application, blend modes, warped layers) are left alone.
 */
#include "render2d_internal.h"
#include "pass_plan.h"

/* An item that draws what a pass drew. */
typedef struct R2dRef_ {
    uint32_t item;
    uint32_t nth;        /* of the items of the pass it is in */
    uint32_t source;     /* the pass */
    uint32_t slot;
} R2dRef_;
enum { R2D_REF_EXTRA, R2D_REF_MASK, R2D_REF_TEX0, R2D_REF_TEX1, R2D_REF_SLOTS };

typedef struct R2dPlacing_ {
    LnvRender2D *r;
    uint32_t *index;     /* pass -> place in the plan, UINT32_MAX = not drawn */
    LnvR2dPlanPass_ *plan;
    R2dRef_ *refs;
    uint32_t ref_count;
    LnvR2dPlanRead_ *reads;
    uint32_t read_count;
} R2dPlacing_;

static uint64_t *r2d_ref_slot(LnvR2dDrawItem_ *it, uint32_t slot)
{
    switch (slot) {
    case R2D_REF_EXTRA: return &it->extra_tex_id;
    case R2D_REF_MASK: return &it->mask_tex_id;
    case R2D_REF_TEX0: return &it->custom_tex0_id;
    default: return &it->custom_tex1_id;
    }
}

/* Whether the shader of `it` takes a rectangle of the texture and stays inside of it, as r2d_move_ref can change it. */
static bool r2d_ref_moves(const LnvRender2D *r, const LnvR2dDrawItem_ *it, uint32_t slot)
{
    if (slot == R2D_REF_MASK) return true;
    if (slot == R2D_REF_EXTRA) return it->draw_kind == LNV_R2D_DRAW_UBER && it->custom_shader == NULL;
    return slot == R2D_REF_TEX0 && it->draw_kind == LNV_R2D_DRAW_CUSTOM &&
           (it->custom_shader == &r->backdrop_shader || it->custom_shader == &r->glass_shader);
}

/* All that draws what a pass drew. */
static LnvResult r2d_collect_refs(R2dPlacing_ *x)
{
    LnvRender2D *r = x->r;
    const LnvR2dPassItem_ *pi;
    uint32_t k, n = 0u;
    for (pi = r->pass_items; pi != NULL; pi = pi->next) n += R2D_REF_SLOTS;
    if (n == 0u) return LNV_OK;
    x->refs = (R2dRef_ *)lnv_arena_alloc(&r->frame_arena, (size_t)n * sizeof(R2dRef_), LNV_R2D_ALIGNOF(R2dRef_));
    if (x->refs == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (pi = r->pass_items; pi != NULL; pi = pi->next) {
        LnvR2dDrawItem_ *it = &r->items[pi->item];
        if (it->pass_idx >= r->pass_count || !r->passes[it->pass_idx].active) continue;
        for (k = 0u; k < R2D_REF_SLOTS; ++k) {
            const uint64_t id = *r2d_ref_slot(it, k);
            R2dRef_ *ref;
            if (!LNV_R2D_IS_PASS_TEX_(id)) continue;
            LNV_ASSERT(x->index[LNV_R2D_PASS_OF_TEX_(id)] != UINT32_MAX);   /* only what nobody reads is discarded */
            ref = &x->refs[x->ref_count++];
            ref->item = pi->item;
            ref->nth = pi->nth;
            ref->source = LNV_R2D_PASS_OF_TEX_(id);
            ref->slot = k;
            if (!r2d_ref_moves(r, it, k)) x->plan[x->index[ref->source]].alone = true;
        }
    }
    return LNV_OK;
}

static void r2d_read(R2dPlacing_ *x, uint32_t source, uint32_t reader)
{
    if (reader == 0u) {
        x->plan[x->index[source]].at_end = true;
        return;
    }
    if (x->reads != NULL) {
        x->reads[x->read_count].from = x->index[source];
        x->reads[x->read_count].to = x->index[reader];
    }
    x->read_count++;
}

/* Who reads whom: only counted while there is no x->reads. */
static void r2d_collect_reads(R2dPlacing_ *x)
{
    LnvRender2D *r = x->r;
    uint32_t i, k, m;
    x->read_count = 0u;
    for (i = 0u; i < x->ref_count; ++i) r2d_read(x, x->refs[i].source, r->items[x->refs[i].item].pass_idx);
    for (i = 1u; i < r->pass_count; ++i) {
        const LnvR2dPass_ *p = &r->passes[i];
        if (x->index[i] == UINT32_MAX) continue;
#if LNV_RENDER2D_HAS_FILTERS
        if (p->filter != NULL) {
            if (LNV_R2D_IS_PASS_TEX_(p->filter->tex0_id)) r2d_read(x, LNV_R2D_PASS_OF_TEX_(p->filter->tex0_id), i);
            if (LNV_R2D_IS_PASS_TEX_(p->filter->tex1_id) && p->filter->tex1_id != p->filter->tex0_id) {
                r2d_read(x, LNV_R2D_PASS_OF_TEX_(p->filter->tex1_id), i);
            }
        }
#endif
        for (k = 0u; p->replay != NULL && k < p->replay->count; ++k) {
            const uint32_t from = p->replay->segs[k].pass;
            for (m = 0u; m < x->ref_count; ++m) {
                const R2dRef_ *ref = &x->refs[m];
                LnvR2dDrawItem_ *it = &r->items[ref->item];
                if (it->pass_idx == from && ref->nth < p->replay->segs[k].item_count && lnv_r2d_replay_shows_(r, it, &r->passes[from], p)) {
                    r2d_read(x, ref->source, i);
                }
            }
        }
    }
}

/* A texture for a group. Not one that the GPU may still be reading. */
static LnvResult r2d_take_texture(LnvRender2D *r, const LnvR2dPlanTexture_ *want, uint32_t *out_slot)
{
    const uint64_t done = lnv_gpu_completed_frame(r->device), frame = lnv_gpu_current_frame(r->device);
    uint32_t i, slot = UINT32_MAX;
    LnvR2dLayerTex_ *lt;
    for (i = 0u; slot == UINT32_MAX && i < r->layer_pool_count; ++i) {
        lt = &r->layer_pool[i];
        if (!lt->in_use_in_canvas && (uint32_t)lt->format == want->format && lt->width == want->width && lt->height == want->height &&
            lt->last_used_frame <= done) {
            slot = i;
        }
    }
    if (slot == UINT32_MAX) {
        LnvGpuTextureDesc td;
        LnvGpuTexture tex;
        LnvResult res;
        if (r->layer_pool_count == r->layer_pool_cap) {
            uint32_t nc = r->layer_pool_cap == 0u ? 8u : r->layer_pool_cap * 2u;
            size_t ob = (size_t)r->layer_pool_cap * sizeof(LnvR2dLayerTex_);
            size_t nb = 0u;
            LnvR2dLayerTex_ *grown;
            if (nc < r->layer_pool_cap || lnv_mul_overflow_size((size_t)nc, sizeof(LnvR2dLayerTex_), &nb)) return LNV_ERR_OUT_OF_MEMORY;
            grown = (LnvR2dLayerTex_ *)lnv_realloc(r->alloc, r->layer_pool, ob, nb, LNV_R2D_ALIGNOF(LnvR2dLayerTex_));
            if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
            r->layer_pool = grown;
            r->layer_pool_cap = nc;
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = want->width;
        td.height = want->height;
        td.format = (LnvGpuFormat)want->format;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.array_layers = 1u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.debug_name = td.format == LNV_GPU_FORMAT_R8_UNORM ? "render2d.mask_pool" : "render2d.layer_pool";
        res = lnv_gpu_texture_create(r->device, &td, NULL, &tex);
        if (res != LNV_OK) return res;
        slot = r->layer_pool_count++;
        lt = &r->layer_pool[slot];
        memset(lt, 0, sizeof(*lt));
        lt->tex = tex;
        lt->format = td.format;
        lt->width = want->width;
        lt->height = want->height;
    }
    lt = &r->layer_pool[slot];
    lt->prev_used_frame = lt->last_used_frame;
    lt->last_used_frame = frame;
    lt->in_use_in_canvas = true;
    *out_slot = slot;
    return LNV_OK;
}

/* What was recorded for a texture of the size `rec`, for the place where `p` is now. */
typedef struct R2dMove_ {
    float kx, ky, ox, oy;
} R2dMove_;

static R2dMove_ r2d_move_of(const LnvR2dPass_ *p, const LnvR2dPlanPass_ *rec)
{
    R2dMove_ m;
    m.kx = (float)rec->tex_w / (float)p->tex_w;
    m.ky = (float)rec->tex_h / (float)p->tex_h;
    m.ox = (float)p->cell_x / (float)p->tex_w;
    m.oy = (float)p->cell_y / (float)p->tex_h;
    return m;
}

static void r2d_move_uv(float uv[2], const R2dMove_ *m)
{
    uv[0] = uv[0] * m->kx + m->ox;
    uv[1] = uv[1] * m->ky + m->oy;
}

static void r2d_move_ref(LnvR2dDrawItem_ *it, uint32_t slot, const R2dMove_ *m)
{
    if (slot == R2D_REF_EXTRA) {
        r2d_move_uv(&it->inst.params[0], m);
        r2d_move_uv(&it->inst.params[2], m);
    } else if (slot == R2D_REF_TEX0) {   /* the constants begin like LnvR2dBackdropParams_, and no two items have the same */
        LnvR2dBackdropParams_ *bp = (LnvR2dBackdropParams_ *)(uintptr_t)it->custom_uniforms;
        bp->map[0] *= m->kx;
        bp->map[1] *= m->ky;
        r2d_move_uv(&bp->map[2], m);
        r2d_move_uv(&bp->lim[0], m);
        r2d_move_uv(&bp->lim[2], m);
    }
}

LnvResult lnv_r2d_place_passes_(LnvRender2D *r, LnvR2dPlan_ *out)
{
    R2dPlacing_ x;
    uint32_t i, n = 0u, *slots, *pass_of;
    LnvResult res;
    memset(out, 0, sizeof(*out));
    memset(&x, 0, sizeof(x));
    x.r = r;
    x.index = (uint32_t *)lnv_arena_alloc(&r->frame_arena, 2u * (size_t)r->pass_count * sizeof(uint32_t), LNV_R2D_ALIGNOF(uint32_t));
    x.plan = (LnvR2dPlanPass_ *)lnv_arena_alloc_zero(&r->frame_arena, (size_t)r->pass_count * sizeof(LnvR2dPlanPass_),
                                                     LNV_R2D_ALIGNOF(LnvR2dPlanPass_));
    if (x.index == NULL || x.plan == NULL) return LNV_ERR_OUT_OF_MEMORY;
    pass_of = x.index + r->pass_count;
    for (i = 0u; i < r->pass_count; ++i) x.index[i] = UINT32_MAX;
    for (i = r->pass_first_run; i != 0u; i = r->passes[i].next_run) {
        const LnvR2dPass_ *p = &r->passes[i];
        LnvR2dPlanPass_ *pp = &x.plan[n];
        if (!p->active) continue;
        pass_of[n] = i;
        x.index[i] = n++;
        pp->width = p->width;
        pp->height = p->height;
        pp->tex_w = p->tex_w;
        pp->tex_h = p->tex_h;
        pp->format = (uint32_t)p->format;
        pp->texel_bytes = lnv_gpu_format_info(p->format)->bytes_per_pixel;
        pp->alone = r->passes_apart;
        pp->clear = p->replay != NULL && p->replay->clear_to_canvas ? 1u : 0u;
    }
    if (n == 0u) return LNV_OK;
    res = r2d_collect_refs(&x);
    if (res != LNV_OK) return res;
#if LNV_RENDER2D_HAS_FILTERS
    for (i = 1u; i < r->pass_count; ++i) {   /* a shader of the application reads both of its textures */
        const LnvR2dFilterDraw_ *d = r->passes[i].filter;
        if (x.index[i] == UINT32_MAX || d == NULL || d->shader != LNV_R2D_FILTER_PS_EFFECT) continue;
        if (LNV_R2D_IS_PASS_TEX_(d->tex0_id)) x.plan[x.index[LNV_R2D_PASS_OF_TEX_(d->tex0_id)]].alone = true;
        if (LNV_R2D_IS_PASS_TEX_(d->tex1_id)) x.plan[x.index[LNV_R2D_PASS_OF_TEX_(d->tex1_id)]].alone = true;
    }
#endif
    r2d_collect_reads(&x);
    if (x.read_count > 0u) {
        x.reads = (LnvR2dPlanRead_ *)lnv_arena_alloc(&r->frame_arena, (size_t)x.read_count * sizeof(LnvR2dPlanRead_),
                                                     LNV_R2D_ALIGNOF(LnvR2dPlanRead_));
        if (x.reads == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r2d_collect_reads(&x);
    }
    res = lnv_r2d_plan_(&r->frame_arena, x.plan, n, x.reads, x.read_count, r->caps.max_texture_2d, out);
    if (res != LNV_OK) return res;

    slots = (uint32_t *)lnv_arena_alloc(&r->frame_arena, (size_t)out->texture_count * sizeof(uint32_t), LNV_R2D_ALIGNOF(uint32_t));
    if (slots == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < out->texture_count; ++i) {
        res = r2d_take_texture(r, &out->textures[i], &slots[i]);
        if (res != LNV_OK) return res;
    }
    for (i = 1u; i < r->pass_count; ++i) {
        LnvR2dPass_ *p = &r->passes[i];
        const LnvR2dPlanPass_ *pp;
        const LnvR2dLayerTex_ *lt;
        if (x.index[i] == UINT32_MAX) continue;
        pp = &x.plan[x.index[i]];
        lt = &r->layer_pool[slots[out->groups[pp->group].texture]];
        p->tex = lt->tex;
        p->tex_w = lt->width;
        p->tex_h = lt->height;
        p->cell_x = pp->x;
        p->cell_y = pp->y;
        p->group = pp->group;
        p->shares = out->groups[pp->group].count > 1u;
    }
    for (i = 0u; i < x.ref_count; ++i) {
        LnvR2dDrawItem_ *it = &r->items[x.refs[i].item];
        const LnvR2dPass_ *p = &r->passes[x.refs[i].source];
        if (p->shares) {
            R2dMove_ m = r2d_move_of(p, &x.plan[x.index[x.refs[i].source]]);
            r2d_move_ref(it, x.refs[i].slot, &m);
        }
        *r2d_ref_slot(it, x.refs[i].slot) = p->tex.id;
    }
    /* A clip says which mask it has where the size of the texture will be. */
    for (i = 0u; i < r->clip_count; ++i) {
        LnvR2dClipEntry_ *ce = &r->clips[i];
        const LnvR2dPass_ *p;
        if ((((uint32_t)(ce->meta[3] + 0.5f)) & LNV_R2D_CLIP_FLAG_MASK) == 0u) continue;
        p = &r->passes[(uint32_t)ce->mask_rect[2]];
        ce->mask_rect[0] -= (float)p->cell_x;
        ce->mask_rect[1] -= (float)p->cell_y;
        ce->mask_rect[2] = 1.0f / (float)p->tex_w;
        ce->mask_rect[3] = 1.0f / (float)p->tex_h;
    }
#if LNV_RENDER2D_HAS_FILTERS
    for (i = 1u; i < r->pass_count; ++i) {
        LnvR2dFilterDraw_ *d = r->passes[i].filter;
        uint32_t k;
        if (x.index[i] == UINT32_MAX || d == NULL) continue;
        for (k = 0u; k < 2u; ++k) {
            uint64_t *id = k == 0u ? &d->tex0_id : &d->tex1_id;
            const LnvR2dPass_ *p;
            if (!LNV_R2D_IS_PASS_TEX_(*id)) continue;
            p = &r->passes[LNV_R2D_PASS_OF_TEX_(*id)];
            if (p->shares) {
                R2dMove_ m = r2d_move_of(p, &x.plan[x.index[LNV_R2D_PASS_OF_TEX_(*id)]]);
                lnv_r2d_filter_move_(d, k, m.kx, m.ky, m.ox, m.oy);
            }
            *id = p->tex.id;
        }
    }
#endif
    for (i = 0u; i < n; ++i) out->order[i] = pass_of[out->order[i]];   /* places in the plan, and now passes */
    return LNV_OK;
}
