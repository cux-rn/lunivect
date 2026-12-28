/*
 * Lunivect Render2D - internal layout of LnvParticles (shared with tests and home helpers).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H
#define LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H

#include "render2d_internal.h"
#include "lunivect/render2d_particles.h"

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
    LnvColor8 color;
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
};

#endif /* LUNIVECT_RENDER2D_PARTICLES_INTERNAL_H */
