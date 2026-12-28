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
    float age;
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

/* Internal hooks shared with ParticleView for reduced-motion home snapping. */
bool lnv_particles_has_homes_(const LnvParticles *p);
void lnv_particles_snap_homes_(LnvParticles *p);

/* Shared scanline sampler used by particles_path.c and particles_text.c (Stage 4). */
typedef struct LnvR2dScanEdge_ {
    double ymin, ymax;
    double x_at_ymin;
    double inv_slope;
    int32_t dir;
} LnvR2dScanEdge_;

LnvResult lnv_r2d_scan_edges_init_from_flat_(const LnvR2dFlatPath_ *flat, double ox, double oy,
                                             double *min_x, double *max_x, double *min_y, double *max_y,
                                             LnvR2dScanEdge_ *edges, uint32_t *io_edge_count);
uint64_t lnv_r2d_scan_edges_(LnvR2dScanEdge_ *edges, uint32_t edge_count, double min_x, double max_x,
                             double min_y, double max_y, double s, LnvFillRule rule, LnvColor8 color,
                             LnvParticleHome *out, uint32_t max, uint32_t *io_written, LnvArena *scratch);
void lnv_r2d_sort_scan_edges_(LnvR2dScanEdge_ *edges, uint32_t edge_count);

#endif /* LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H */
