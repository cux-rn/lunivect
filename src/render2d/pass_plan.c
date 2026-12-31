/*
 * Lunivect Render2D - which passes are drawn side by side. See pass_plan.h.
 * SPDX-License-Identifier: MIT
 *
 * A pass that reads nothing is on level 1, every other one a level above the highest that it reads. Passes on the same level do not
 * need each other, so they can go into one render pass, whatever they are: cards with a shadow, each a layer, two blurs and the shadow,
 * become four passes instead of four for each card. What they draw lives longer that way: all the layers until the last shadow is
 * done. Where that takes much more memory, the canvas is cut into parts, one after the other, and each uses the textures of the one
 * before.
 */
#include "pass_plan.h"

#include <string.h>

#define PLAN_ALIGN sizeof(uint64_t)            /* the largest member of what is allocated here */
#define PLAN_SPARE_BYTES (UINT64_C(1) << 20)   /* what sharing may take in any case */

typedef struct Plan_ {
    LnvR2dPlanPass_ *passes;
    uint32_t count;
    const LnvR2dPlanRead_ *reads;
    uint32_t read_count;
    uint32_t *first;      /* what pass i reads is from[first[i] .. first[i + 1]) */
    uint32_t *from;
    uint32_t *level;
    uint32_t *next;       /* the next pass of the same group, UINT32_MAX = none */
    uint32_t *tail;       /* per group */
    uint64_t *area;       /* per group: of its cells, with the gaps */
    uint32_t max_dim;
    LnvR2dPlan_ *out;
} Plan_;

static uint32_t plan_max(uint32_t a, uint32_t b) { return a > b ? a : b; }
static uint32_t plan_min(uint32_t a, uint32_t b) { return a < b ? a : b; }

/* Powers of two, so that the middle of every texel is an exact number: else a sampler that cuts the position off takes 1/256 of the
 * texel before. */
static uint32_t plan_dim(uint32_t v, uint32_t max_dim)
{
    uint32_t p = 64u;
    while (p < v) p *= 2u;
    return p < max_dim ? p : max_dim;
}

static bool plan_shares(const Plan_ *p, uint32_t i)
{
    const LnvR2dPlanPass_ *a = &p->passes[i];
    return !a->alone && a->width <= p->max_dim && a->height <= p->max_dim;
}

/* Rows of cells from the highest to the lowest, a texel between them. The height, and the places if `place`. */
static uint32_t plan_rows(const Plan_ *p, const LnvR2dPlanGroup_ *g, uint32_t width, bool place)
{
    uint32_t k, x = 0u, y = 0u, row = 0u;
    for (k = 0u; k < g->count; ++k) {
        LnvR2dPlanPass_ *a = &p->passes[p->out->order[g->first + k]];
        if (k == 0u) row = a->height;
        if (x > 0u && x + a->width > width) {
            y += row + 1u;
            x = 0u;
            row = a->height;
        }
        if (place) {
            a->x = x;
            a->y = y;
        }
        x += a->width + 1u;
    }
    return y + row;
}

static void plan_pack(const Plan_ *p, LnvR2dPlanGroup_ *g)
{
    uint32_t *o = p->out->order + g->first;
    uint32_t i, k, widest = 0u, all = 0u, w;
    uint64_t best = UINT64_MAX;
    for (i = 0u; i < g->count; ++i) {
        const uint32_t it = o[i], h = p->passes[it].height;
        if (p->passes[it].width > widest) widest = p->passes[it].width;
        if (all <= p->max_dim) all += p->passes[it].width + 1u;
        for (k = i; k > 0u && p->passes[o[k - 1u]].height < h; --k) o[k] = o[k - 1u];
        o[k] = it;
    }
    g->width = g->height = 0u;
    for (w = plan_dim(widest, p->max_dim);; w = plan_dim(w + 1u, p->max_dim)) {
        const uint32_t h = plan_rows(p, g, w, false);
        const uint32_t dim = plan_dim(h, p->max_dim);
        const uint64_t area = (uint64_t)w * dim;
        if (h <= p->max_dim && (area < best || (area == best && plan_max(w, dim) < plan_max(g->width, g->height)))) {
            best = area;
            g->width = w;
            g->height = dim;
        }
        if (w >= p->max_dim || w >= all) break;
    }
    (void)plan_rows(p, g, g->width, true);
}

/* Add pass i to a group from `begin` on, or to a new one. */
static void plan_add(const Plan_ *p, uint32_t i, uint32_t begin)
{
    LnvR2dPlan_ *out = p->out;
    LnvR2dPlanPass_ *a = &p->passes[i];
    const uint64_t side = (uint64_t)p->max_dim + 1u, cell = ((uint64_t)a->width + 1u) * ((uint64_t)a->height + 1u);
    const bool shares = plan_shares(p, i) && begin != UINT32_MAX;
    LnvR2dPlanGroup_ *g;
    uint32_t k;
    p->next[i] = UINT32_MAX;
    for (k = shares ? begin : out->group_count; k < out->group_count; ++k) {
        const LnvR2dPlanPass_ *head;
        uint32_t high;
        g = &out->groups[k];
        head = &p->passes[g->first];
        if (g->level != p->level[i] || head->format != a->format || head->clear != a->clear || p->area[k] == UINT64_MAX) continue;
        /* Rows like these are never higher than twice the area by the width and the highest cell. */
        high = plan_max(g->height, a->height);
        if (2u * (p->area[k] + cell) + ((uint64_t)high + 1u) * side > side * side) continue;
        p->next[p->tail[k]] = i;
        p->tail[k] = i;
        p->area[k] += cell;
        g->height = high;
        g->count++;
        a->group = k;
        return;
    }
    k = out->group_count++;
    g = &out->groups[k];
    memset(g, 0, sizeof(*g));
    g->first = i;   /* the head of the list, until plan_groups has put them in order */
    g->count = 1u;
    g->level = p->level[i];
    g->height = a->height;
    p->tail[k] = i;
    p->area[k] = shares ? cell : UINT64_MAX;
    a->group = k;
}

/* Groups for `parts` parts, 0: each pass on its own. */
static void plan_groups(const Plan_ *p, uint32_t parts)
{
    LnvR2dPlan_ *out = p->out;
    uint64_t total = 0u, sum = 0u;
    uint32_t i, k, m, begin = 0u, part_begin = 0u, at = 0u;
    for (i = 0u; i < p->count; ++i) {
        if (plan_shares(p, i)) total += (uint64_t)p->passes[i].width * p->passes[i].height * p->passes[i].texel_bytes;
    }
    out->group_count = 0u;
    for (i = 0u; i <= p->count; ++i) {
        const bool cut = i == p->count || parts == 0u || (sum * parts >= total && p->first[i] == p->first[i + 1u] && i > part_begin);
        if (cut) {   /* the groups of the part that is over, by level */
            for (k = begin + 1u; k < out->group_count; ++k) {
                const LnvR2dPlanGroup_ g = out->groups[k];
                for (m = k; m > begin && out->groups[m - 1u].level > g.level; --m) out->groups[m] = out->groups[m - 1u];
                out->groups[m] = g;
            }
            begin = out->group_count;
            part_begin = i;
            sum = 0u;
        }
        if (i == p->count) break;
        p->level[i] = 1u;
        for (k = p->first[i]; k < p->first[i + 1u]; ++k) {
            const uint32_t from = p->from[k];
            if (from >= part_begin && p->level[from] >= p->level[i]) p->level[i] = p->level[from] + 1u;
        }
        if (plan_shares(p, i)) sum += (uint64_t)p->passes[i].width * p->passes[i].height * p->passes[i].texel_bytes;
        plan_add(p, i, parts == 0u ? UINT32_MAX : begin);
    }
    for (k = 0u; k < out->group_count; ++k) {
        LnvR2dPlanGroup_ *g = &out->groups[k];
        uint32_t it = g->first;
        g->first = at;
        for (; it != UINT32_MAX; it = p->next[it]) {
            p->passes[it].group = k;
            p->passes[it].x = p->passes[it].y = 0u;
            out->order[at++] = it;
        }
        if (g->count > 1u) {
            plan_pack(p, g);
        } else {
            g->width = p->passes[out->order[g->first]].tex_w;
            g->height = p->passes[out->order[g->first]].tex_h;
        }
    }
}

static uint64_t plan_bytes(uint32_t w, uint32_t h, uint32_t texel) { return (uint64_t)w * h * texel; }

static void plan_textures(const Plan_ *p)
{
    LnvR2dPlan_ *out = p->out;
    uint32_t i, k;
    for (k = 0u; k < out->group_count; ++k) out->groups[k].last = k;
    for (i = 0u; i < p->count; ++i) {
        if (p->passes[i].at_end) out->groups[p->passes[i].group].last = LNV_R2D_PLAN_AT_END;
    }
    for (i = 0u; i < p->read_count; ++i) {
        LnvR2dPlanGroup_ *g = &out->groups[p->passes[p->reads[i].from].group];
        const uint32_t to = p->passes[p->reads[i].to].group;
        if (to > g->last) g->last = to;
    }
    out->texture_count = 0u;
    out->bytes = 0u;
    for (k = 0u; k < out->group_count; ++k) {
        LnvR2dPlanGroup_ *g = &out->groups[k];
        const LnvR2dPlanPass_ *head = &p->passes[out->order[g->first]];
        const bool shared = g->count > 1u;
        uint64_t least = plan_bytes(g->width, g->height, head->texel_bytes);
        LnvR2dPlanTexture_ *t;
        uint32_t best = out->texture_count;
        for (i = 0u; i < out->texture_count && least > 0u; ++i) {   /* one that nobody reads any more; a shared one may grow */
            uint64_t more;
            t = &out->textures[i];
            if (t->last >= k || t->format != head->format || t->shared != shared) continue;
            if (!shared && (t->width != g->width || t->height != g->height)) continue;
            more = plan_bytes(plan_max(t->width, g->width), plan_max(t->height, g->height), t->texel_bytes) -
                   plan_bytes(t->width, t->height, t->texel_bytes);
            if (more < least) {
                least = more;
                best = i;
            }
        }
        t = &out->textures[best];
        if (best == out->texture_count) {
            out->texture_count++;
            t->width = g->width;
            t->height = g->height;
            t->format = head->format;
            t->texel_bytes = head->texel_bytes;
            t->shared = shared;
        } else {
            t->width = plan_max(t->width, g->width);
            t->height = plan_max(t->height, g->height);
        }
        t->last = g->last;
        g->texture = best;
        out->bytes += least;
    }
}

LnvResult lnv_r2d_plan_(LnvArena *arena, LnvR2dPlanPass_ *passes, uint32_t count, const LnvR2dPlanRead_ *reads, uint32_t read_count,
                        uint32_t max_dim, LnvR2dPlan_ *out)
{
    static const uint8_t k_parts[] = {1u, 2u, 3u, 4u, 6u, 8u, 12u, 16u};
    const size_t n = (size_t)count, m = (size_t)read_count;
    uint32_t *words;
    Plan_ p;
    uint32_t i, k, apart;
    memset(out, 0, sizeof(*out));
    memset(&p, 0, sizeof(p));
    if (count == 0u) return LNV_OK;
    p.passes = passes;
    p.count = count;
    p.reads = reads;
    p.read_count = read_count;
    p.max_dim = plan_min(max_dim, LNV_R2D_PLAN_MAX_DIM);
    p.out = out;
    words = (uint32_t *)lnv_arena_alloc_zero(arena, (6u * n + 2u + m) * sizeof(uint32_t), PLAN_ALIGN);
    p.area = (uint64_t *)lnv_arena_alloc(arena, n * sizeof(uint64_t), PLAN_ALIGN);
    out->groups = (LnvR2dPlanGroup_ *)lnv_arena_alloc(arena, n * sizeof(*out->groups), PLAN_ALIGN);
    out->textures = (LnvR2dPlanTexture_ *)lnv_arena_alloc(arena, n * sizeof(*out->textures), PLAN_ALIGN);
    if (words == NULL || p.area == NULL || out->groups == NULL || out->textures == NULL) return LNV_ERR_OUT_OF_MEMORY;
    out->order = words;
    p.level = words + n;
    p.next = words + 2u * n;
    p.tail = words + 3u * n;
    p.first = words + 4u * n;           /* n + 2 of them */
    p.from = words + 6u * n + 2u;
    for (i = 0u; i < read_count; ++i) p.first[reads[i].to + 2u]++;
    for (i = 2u; i <= count; ++i) p.first[i + 1u] += p.first[i];
    for (i = 0u; i < read_count; ++i) p.from[p.first[reads[i].to + 1u]++] = reads[i].from;

    plan_groups(&p, 0u);
    plan_textures(&p);
    apart = out->group_count;
    out->bytes_apart = out->bytes;
    for (k = 0u; k < (uint32_t)sizeof(k_parts); ++k) {
        plan_groups(&p, k_parts[k]);
        if (out->group_count == apart) break;   /* there is nothing to put together */
        plan_textures(&p);
        if (out->bytes <= out->bytes_apart + (out->bytes_apart / 4u > PLAN_SPARE_BYTES ? out->bytes_apart / 4u : PLAN_SPARE_BYTES)) return LNV_OK;
    }
    plan_groups(&p, 0u);
    plan_textures(&p);
    return LNV_OK;
}
