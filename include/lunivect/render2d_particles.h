/*
 * Lunivect Render2D - 2D particle pool for UI effects (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 *
 * Unlinked when unused. One LnvParticles holds one pool of one style; create two for two kinds.
 *
 * @stability experimental
 */
#ifndef LUNIVECT_RENDER2D_PARTICLES_H
#define LUNIVECT_RENDER2D_PARTICLES_H

#include "lunivect/render2d.h"

LNV_EXTERN_C_BEGIN

/** Opaque particle pool. @stability experimental */
typedef struct LnvParticles LnvParticles;

#define LNV_PARTICLES_MAX 16384u
#define LNV_PARTICLE_MAX_COLORS 8u
#define LNV_PARTICLE_MAX_FORCES 8u

/** Shape drawn for each particle in a pool. @stability experimental */
typedef uint32_t LnvParticleLook;
#define LNV_PARTICLE_DISC   0u
#define LNV_PARTICLE_SOFT   1u   /* a disc without an edge: glow, dust */
#define LNV_PARTICLE_RECT   2u
#define LNV_PARTICLE_STREAK 3u   /* a line along the way it has come in the last `streak` seconds */
#define LNV_PARTICLE_IMAGE  4u

/** Parameters of a particle pool. No number may be larger than 1,000,000 or smaller than -1,000,000; the same is true for homes, forces
 * and bursts, and a particle that gets farther away than that is gone. @stability experimental */
typedef struct LnvParticleStyle {
    uint32_t size;                 /* = sizeof(LnvParticleStyle) */
    /* Birth */
    float rate;                    /* per second; 0: only lnv_particles_burst */
    LnvRect area;                  /* where; a point if it has no size, a line if it has only one side */
    bool ellipse;                  /* the ellipse in `area` instead */
    bool edge;                     /* only on its edge */
    float life_min, life_max;      /* seconds, > 0 */
    float speed_min, speed_max;    /* DIP per second */
    float angle, spread;           /* radians. 0: to the right, PI / 2: down. `spread`: the whole fan, 2 PI: everywhere */
    /* Way */
    LnvVec2 gravity;               /* DIP per second^2; also wind */
    float drag;                    /* what is lost of the speed in one second, 0..1. Not while `home_time` pulls: that has its own */
    float turbulence;              /* DIP per second^2; 0: none */
    float turbulence_size;         /* DIP, how large the swirls are, > 0 */
    float home_time;               /* seconds until it is about home again; 0: nothing pulls it */
    float spin_min, spin_max;      /* radians per second */
    float tumble_min, tumble_max;  /* radians per second: paper that turns over, its width becomes 0 and grows again */
    bool along;                    /* turned the way it flies; `spin` does not count then */
    /* Look */
    LnvParticleLook look;
    LnvRender2DImage image;        /* of LNV_PARTICLE_IMAGE, borrowed; tinted with the colour */
    LnvCanvasBlend blend;
    float size_min, size_max;      /* DIP, the width when it is born */
    float size_end;                /* what it is multiplied with at the end of its life */
    float aspect;                  /* height / width */
    float streak;                  /* seconds */
    float fade_in, fade_out;       /* shares of its life, 0..1 */
    LnvColor8 colors[LNV_PARTICLE_MAX_COLORS];
    uint32_t color_count;          /* 1..8 */
    bool colors_over_life;         /* goes through them while it lives; false: it is born with one of them */
} LnvParticleStyle;

/** Local radial and tangential acceleration field. @stability experimental */
typedef struct LnvParticleForce {
    LnvVec2 at;
    float radius;                  /* DIP, > 0: nothing beyond it */
    float push;                    /* DIP per second^2 in the middle, falls to 0 at `radius`. > 0: away, < 0: towards it */
    float swirl;                   /* the same, sideways */
} LnvParticleForce;

/** Target home position and colour for a home-bound particle. @stability experimental */
typedef struct LnvParticleHome {
    LnvVec2 at;
    LnvColor8 color;               /* instead of the colours of the style */
} LnvParticleHome;

/** White discs of 4 DIP, 1 second, in all directions. @return Value. @ownership Value return. @thread any-thread
 * @stability experimental */
LNV_INLINE LnvParticleStyle lnv_particle_style_default(void)
{
    LnvParticleStyle s;
    uint32_t i;
    s.size = (uint32_t)sizeof(LnvParticleStyle);
    s.rate = 0.0f;
    s.area = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    s.ellipse = false;
    s.edge = false;
    s.life_min = 1.0f;
    s.life_max = 1.0f;
    s.speed_min = 40.0f;
    s.speed_max = 80.0f;
    s.angle = 0.0f;
    s.spread = 6.28318530717958647692f;
    s.gravity = lnv_vec2(0.0f, 0.0f);
    s.drag = 0.0f;
    s.turbulence = 0.0f;
    s.turbulence_size = 64.0f;
    s.home_time = 0.0f;
    s.spin_min = 0.0f;
    s.spin_max = 0.0f;
    s.tumble_min = 0.0f;
    s.tumble_max = 0.0f;
    s.along = false;
    s.look = LNV_PARTICLE_DISC;
    s.image.id = 0u;
    s.blend = LNV_CANVAS_BLEND_NORMAL;
    s.size_min = 4.0f;
    s.size_max = 4.0f;
    s.size_end = 1.0f;
    s.aspect = 1.0f;
    s.streak = 0.05f;
    s.fade_in = 0.0f;
    s.fade_out = 0.0f;
    s.colors[0] = lnv_color8(255u, 255u, 255u, 255u);
    for (i = 1u; i < LNV_PARTICLE_MAX_COLORS; ++i) {
        s.colors[i] = lnv_color8(0u, 0u, 0u, 0u);
    }
    s.color_count = 1u;
    s.colors_over_life = false;
    return s;
}

/** Tumbling colourful paper confetti preset (burst-driven). @return Value. @ownership Value return. @thread any-thread
 * @stability experimental */
LNV_INLINE LnvParticleStyle lnv_particle_style_confetti(void)
{
    LnvParticleStyle s = lnv_particle_style_default();
    s.life_min = 1.6f;
    s.life_max = 2.6f;
    s.speed_min = 140.0f;
    s.speed_max = 320.0f;
    s.angle = -1.57079632679489661923f;
    s.spread = 1.4f;
    s.gravity = lnv_vec2(0.0f, 380.0f);
    s.drag = 0.45f;
    s.turbulence = 45.0f;
    s.turbulence_size = 64.0f;
    s.spin_min = -4.0f;
    s.spin_max = 4.0f;
    s.tumble_min = 5.0f;
    s.tumble_max = 11.0f;
    s.look = LNV_PARTICLE_RECT;
    s.size_min = 6.0f;
    s.size_max = 10.0f;
    s.aspect = 0.55f;
    s.fade_in = 0.03f;
    s.fade_out = 0.25f;
    s.colors[0] = lnv_color8(255u, 89u, 94u, 255u);
    s.colors[1] = lnv_color8(255u, 202u, 58u, 255u);
    s.colors[2] = lnv_color8(138u, 201u, 38u, 255u);
    s.colors[3] = lnv_color8(25u, 130u, 196u, 255u);
    s.colors[4] = lnv_color8(106u, 76u, 147u, 255u);
    s.colors[5] = lnv_color8(255u, 146u, 76u, 255u);
    s.color_count = 6u;
    return s;
}

/** Gentle drifting snow preset (rate-driven). @return Value. @ownership Value return. @thread any-thread
 * @stability experimental */
LNV_INLINE LnvParticleStyle lnv_particle_style_snow(void)
{
    LnvParticleStyle s = lnv_particle_style_default();
    s.rate = 40.0f;
    s.life_min = 4.0f;
    s.life_max = 8.0f;
    s.speed_min = 18.0f;
    s.speed_max = 42.0f;
    s.angle = 1.57079632679489661923f;
    s.spread = 0.45f;
    s.gravity = lnv_vec2(0.0f, 8.0f);
    s.drag = 0.2f;
    s.turbulence = 28.0f;
    s.turbulence_size = 90.0f;
    s.look = LNV_PARTICLE_SOFT;
    s.size_min = 3.0f;
    s.size_max = 8.0f;
    s.size_end = 0.9f;
    s.fade_in = 0.15f;
    s.fade_out = 0.25f;
    s.colors[0] = lnv_color8(255u, 255u, 255u, 235u);
    s.colors[1] = lnv_color8(220u, 238u, 255u, 200u);
    s.color_count = 2u;
    return s;
}

/** Additive fiery sparks preset (burst-driven). @return Value. @ownership Value return. @thread any-thread
 * @stability experimental */
LNV_INLINE LnvParticleStyle lnv_particle_style_sparks(void)
{
    LnvParticleStyle s = lnv_particle_style_default();
    s.life_min = 0.35f;
    s.life_max = 0.85f;
    s.speed_min = 180.0f;
    s.speed_max = 420.0f;
    s.angle = -1.57079632679489661923f;
    s.spread = 2.4f;
    s.gravity = lnv_vec2(0.0f, 520.0f);
    s.drag = 0.55f;
    s.turbulence = 30.0f;
    s.turbulence_size = 40.0f;
    s.along = true;
    s.look = LNV_PARTICLE_STREAK;
    s.blend = LNV_CANVAS_BLEND_ADD;
    s.size_min = 2.0f;
    s.size_max = 3.5f;
    s.size_end = 0.4f;
    s.streak = 0.045f;
    s.fade_in = 0.05f;
    s.fade_out = 0.5f;
    s.colors[0] = lnv_color8(255u, 250u, 210u, 255u);
    s.colors[1] = lnv_color8(255u, 160u, 40u, 255u);
    s.colors[2] = lnv_color8(220u, 55u, 15u, 255u);
    s.color_count = 3u;
    s.colors_over_life = true;
    return s;
}

/** Slow ambient floating dust preset (rate-driven). @return Value. @ownership Value return. @thread any-thread
 * @stability experimental */
LNV_INLINE LnvParticleStyle lnv_particle_style_dust(void)
{
    LnvParticleStyle s = lnv_particle_style_default();
    s.rate = 12.0f;
    s.life_min = 5.0f;
    s.life_max = 10.0f;
    s.speed_min = 4.0f;
    s.speed_max = 14.0f;
    s.gravity = lnv_vec2(0.0f, -2.0f);
    s.drag = 0.15f;
    s.turbulence = 12.0f;
    s.turbulence_size = 110.0f;
    s.look = LNV_PARTICLE_SOFT;
    s.size_min = 2.0f;
    s.size_max = 5.0f;
    s.size_end = 0.8f;
    s.fade_in = 0.3f;
    s.fade_out = 0.35f;
    s.colors[0] = lnv_color8(255u, 246u, 224u, 110u);
    s.colors[1] = lnv_color8(220u, 232u, 255u, 90u);
    s.color_count = 2u;
    return s;
}

/**
 * Create a particle pool of up to `capacity` (1..LNV_PARTICLES_MAX) particles. All pool memory is allocated here.
 * @return LNV_OK on success, LNV_ERR_INVALID_ARGUMENT for bad parameters, LNV_ERR_OUT_OF_MEMORY on allocation failure.
 * @ownership Caller owns `*out` and must destroy it with lnv_particles_destroy. Borrows `ctx` until destroy.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API LnvResult lnv_particles_create(LnvContext *ctx, uint32_t capacity, uint64_t seed,
                                       const LnvParticleStyle *style, LnvParticles **out);

/**
 * Destroy a particle pool (NULL is a no-op).
 * @return void.
 * @ownership Releases `p`.
 * @thread any-thread (not concurrent with other calls on `p`)
 * @stability experimental
 */
LNV_API void lnv_particles_destroy(LnvParticles *p);

/**
 * Replace the pool's style. Living particles keep what they were born with. Invalid styles leave `p` unchanged.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Borrows `p` and `style`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API LnvResult lnv_particles_set_style(LnvParticles *p, const LnvParticleStyle *style);

/**
 * Read the pool's current style (NULL if `p` is NULL).
 * @return Borrowed pointer valid until the next lnv_particles_set_style or lnv_particles_destroy.
 * @ownership Borrowed from `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API const LnvParticleStyle *lnv_particles_style(const LnvParticles *p);

/**
 * Enable or disable continuous `rate` emission (true initially).
 * @return void.
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API void lnv_particles_set_emitting(LnvParticles *p, bool emitting);

/**
 * Immediately spawn up to `count` particles from `area` shifted by `at`.
 * @return Number of particles actually spawned (bounded by remaining capacity).
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API uint32_t lnv_particles_burst(LnvParticles *p, LnvVec2 at, uint32_t count);

/**
 * Add an outward impulse of `speed` DIP/s away from `from` to every live particle.
 * @return void.
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API void lnv_particles_kick(LnvParticles *p, LnvVec2 from, float speed);

/**
 * Remove all live particles (and homes, if any).
 * @return void.
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API void lnv_particles_clear(LnvParticles *p);

/**
 * Set up to LNV_PARTICLE_MAX_FORCES local force fields (copied). Invalid arguments leave existing forces unchanged.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Borrows `p` and `forces`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API LnvResult lnv_particles_set_forces(LnvParticles *p, const LnvParticleForce *forces, uint32_t count);

/**
 * Switch the pool into home-bound mode with `count` target homes (copied). Passing `count == 0` clears homes
 * and particles. Exceeding capacity returns LNV_ERR_LIMIT_EXCEEDED without changing `p`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED.
 * @ownership Borrows `p` and `homes`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API LnvResult lnv_particles_set_homes(LnvParticles *p, const LnvParticleHome *homes, uint32_t count);

/**
 * Sample grid-aligned particle homes inside `path` using scanlines (flattening curves to 0.1 DIP).
 * Automatically widens `spacing` (clamped >= 0.25 DIP) if more than `max` points fit, if there were more than 65,536 rows or columns, or if
 * all lines together crossed the rows more than about four million times. Where the wider grid would miss a thin shape, every so many
 * points of the finer one are taken instead: whatever gets a point at `spacing` gets at least one.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (a point more than 10 million DIP away, or far too many curves), or
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `path` and writes into caller-owned `out`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_particle_homes_from_path(const LnvPathData *path, LnvFillRule rule, float spacing, LnvColor8 color,
                                               LnvParticleHome *out, uint32_t max, uint32_t *out_count);

/**
 * Sample grid-aligned particle homes from non-premultiplied RGBA8 pixels whose alpha >= 128, laid over `dst`.
 * Automatically widens `spacing` (clamped >= 0.25 DIP) if more than `max` points fit, or if there were more than 16,777,216 to look at.
 * A row that the wider grid would miss is treated as in lnv_particle_homes_from_path.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED (`dst` is more than 10 million DIP away or wide).
 * @ownership Borrows `rgba` and writes into caller-owned `out`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_particle_homes_from_pixels(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride,
                                                 LnvRect dst, float spacing, LnvParticleHome *out, uint32_t max,
                                                 uint32_t *out_count);

/**
 * Advance the simulation by `dt_ns` nanoseconds (<= 0 is a no-op; > 60 s clamps to 60 s; sub-steps <= 1/60 s).
 * @return void.
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API void lnv_particles_advance(LnvParticles *p, int64_t dt_ns);

/**
 * Draw all visible live particles onto `canvas` with `origin` added to every position. Does not modify `p`.
 * @return void (errors recorded on `canvas`).
 * @ownership Borrows `p` and `canvas`.
 * @thread owner thread of `canvas`
 * @stability experimental
 */
LNV_API void lnv_particles_draw(const LnvParticles *p, LnvCanvas *canvas, LnvVec2 origin);

/**
 * Current number of live particles in `p` (0 if `p` is NULL).
 * @return Live particle count.
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API uint32_t lnv_particles_count(const LnvParticles *p);

/**
 * True when further lnv_particles_advance calls will produce no change that can be seen. Homes with gravity or turbulence, or with
 * rectangles that spin or tumble, never come to rest.
 * @return True if at rest (or if `p` is NULL).
 * @ownership Borrows `p`.
 * @thread any-thread (external sync per pool)
 * @stability experimental
 */
LNV_API bool lnv_particles_at_rest(const LnvParticles *p);

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER2D_PARTICLES_H */
