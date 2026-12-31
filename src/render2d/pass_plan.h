/*
 * Lunivect Render2D - which of the passes of a canvas are drawn side by side in one texture, and which textures they take
 * (T6-REF-02, docs/decisions/2026-12-31-passes-together.md). Knows sizes and who reads whom, and nothing about a GPU.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_PASS_PLAN_H
#define LUNIVECT_RENDER2D_PASS_PLAN_H

#include "lunivect/core/base.h"
#include "lunivect/core/memory.h"

#define LNV_R2D_PLAN_MAX_DIM 4096u   /* of a texture that several share */
#define LNV_R2D_PLAN_AT_END UINT32_MAX

typedef struct LnvR2dPlanPass_ {
    uint32_t width, height;     /* what it draws, in texels; not 0 */
    uint32_t tex_w, tex_h;      /* the texture it takes if it has one for itself, at least that large */
    uint32_t format;            /* any number that tells formats apart */
    uint32_t texel_bytes;
    uint32_t clear;             /* only passes that begin with the same colour can share a texture */
    bool alone;                 /* what it draws, or who reads it, needs a texture that begins with it */
    bool at_end;                /* read after all the others, by what is drawn to the main target */
    /* Out */
    uint32_t group;
    uint32_t x, y;              /* where in the texture of the group it goes */
} LnvR2dPlanPass_;

/* Pass `to` reads what pass `from` drew; from < to. */
typedef struct LnvR2dPlanRead_ {
    uint32_t from, to;
} LnvR2dPlanRead_;

/* Passes order[first .. first + count) are drawn in one render pass, into textures[texture]. */
typedef struct LnvR2dPlanGroup_ {
    uint32_t first, count;
    uint32_t texture;
    uint32_t level;
    uint32_t last;              /* the last group that reads it, LNV_R2D_PLAN_AT_END, or itself if none does */
    uint32_t width, height;     /* it needs a texture of this size */
} LnvR2dPlanGroup_;

typedef struct LnvR2dPlanTexture_ {
    uint32_t width, height, format;
    uint32_t texel_bytes;
    bool shared;                /* the last two are for the plan itself */
    uint32_t last;
} LnvR2dPlanTexture_;

typedef struct LnvR2dPlan_ {
    uint32_t *order;            /* all the passes, group by group; groups run one after the other */
    LnvR2dPlanGroup_ *groups;
    uint32_t group_count;
    LnvR2dPlanTexture_ *textures;
    uint32_t texture_count;
    uint64_t bytes;             /* of the textures */
    uint64_t bytes_apart;       /* and if each pass had been drawn on its own */
} LnvR2dPlan_;

/* `passes` are in an order in which they could run one by one. The plan and what it needs meanwhile are in `arena`.
 * `max_dim`: the largest texture of the device. */
LnvResult lnv_r2d_plan_(LnvArena *arena, LnvR2dPlanPass_ *passes, uint32_t count, const LnvR2dPlanRead_ *reads, uint32_t read_count,
                        uint32_t max_dim, LnvR2dPlan_ *out);

#endif /* LUNIVECT_RENDER2D_PASS_PLAN_H */
