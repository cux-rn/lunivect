/*
 * Lunivect Render2D - internal layout of LnvParticles (shared with tests and home helpers).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H
#define LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H

#include "render2d_internal.h"
#include "lunivect/render2d_particles.h"

#if defined(_MSC_VER)
#  define R2D_P_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#  define R2D_P_NOINLINE __attribute__((noinline))
#else
#  define R2D_P_NOINLINE
#endif

typedef struct LnvParticleItem_ {
    float x, y;
    float vx, vy;
    float age;                /* with homes: how wide it was when it got this home */
    float life;
    float size0;
    float rot;
    float spin;
    float tumble_phase;
    float tumble;
    float hx, hy;
    float color_t;
    LnvColor8 color;
    LnvColor8 color0;
} LnvParticleItem_;

typedef struct LnvParticleWave_ {
    float kx, ky;
    float omega;
    float phase;
    float amp;
} LnvParticleWave_;

struct LnvParticles {
    const LnvAllocator *alloc;
    LnvParticleStyle style;
    LnvParticleForce forces[LNV_PARTICLE_MAX_FORCES];
    LnvParticleWave_ waves[3];
    LnvParticleItem_ *items;
    uint32_t capacity;
    uint32_t count;
    uint32_t force_count;
    uint64_t rng;
    double time_s;
    float emit_accum;
    bool emitting;
    bool has_homes;
};

/* For ParticleView, when there is to be less motion: particles with homes are at home, the others are gone, except for a pool that goes
 * on making new ones. Whether that ended something. */
bool lnv_particles_settle_(LnvParticles *p);
bool lnv_particles_has_homes_(const LnvParticles *p);

/* No grid has more lines than this in one direction: a shape can be 1e30 high, or nearly empty. */
#define LNV_R2D_SCAN_MAX_LINES_ 65536u
/* Nor are its rows met more often than this by all edges together: a hatched shape has thousands in each row. */
#define LNV_R2D_SCAN_MAX_MET_ 4194304.0

/* A finer grid had `had` points, too many, and this one has `total`: whether it is so wide that it misses the shape, as with a line that
 * is thinner than the grid. Then every so many points of the finer one are taken instead. */
LNV_INLINE bool lnv_r2d_scan_misses_(uint64_t had, uint64_t total, uint32_t max)
{
    return had > 0u && total * 4u < max;
}

/* Points of a grid inside of shapes, row by row (particles_path.c). */
typedef struct LnvR2dScanEdge_ {
    double y0, y1;            /* y0 < y1 */
    double x0, slope;         /* where it is at y0, and how far to the right it goes for each step down */
    int32_t dir;              /* 1: it was drawn downwards, -1: upwards */
} LnvR2dScanEdge_;

typedef struct LnvR2dScan_ {
    LnvArena scratch;         /* one flattened path */
    LnvR2dScanEdge_ *edges;
    uint32_t count, capacity;
    double x0, y0, x1, y1;    /* the box around all of them */
    double height;            /* of all of them together: with the size of the grid it says how often they are met */
} LnvR2dScan_;

typedef struct LnvR2dScanPart_ {   /* edges that are one shape */
    uint32_t first, count;
    LnvColor8 color;
} LnvR2dScanPart_;

void lnv_r2d_scan_init_(LnvR2dScan_ *scan);
void lnv_r2d_scan_free_(LnvR2dScan_ *scan);
LnvResult lnv_r2d_scan_add_(LnvR2dScan_ *scan, const LnvPathData *path, double dx, double dy);   /* moved by dx, dy */
LnvResult lnv_r2d_scan_homes_(LnvR2dScan_ *scan, const LnvR2dScanPart_ *parts, uint32_t part_count, LnvFillRule rule, float spacing,
                              LnvParticleHome *out, uint32_t max, uint32_t *out_count);

#endif /* LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H */
