/*
 * Lunivect Render2D - 2D particle pool for UI effects (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"

#define R2D_P_DEFAULT_SEED 0x9E3779B97F4A7C15ULL
#define R2D_P_MAX_DIST2    1e12f
#define R2D_P_HOME_Z       6.2f /* (1 + 6.2) * exp(-6.2) = 0.0146 < 2% after home_time */

static uint64_t r2d_p_rng_u64(uint64_t *state)
{
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static float r2d_p_rng_f01(uint64_t *state)
{
    return (float)(r2d_p_rng_u64(state) >> 40) * (1.0f / 16777216.0f);
}

static float r2d_p_rng_range(uint64_t *state, float lo, float hi)
{
    return lo + (hi - lo) * r2d_p_rng_f01(state);
}

static float r2d_p_fast_cos(float x)
{
    float u = x * 0.15915494309189533577f;
    float t, s = 1.0f, x2;
    u -= floorf(u + 0.5f);
    t = fabsf(u) * LNV_R2D_TWO_PI;
    if (t > 1.57079632679489661923f) {
        t = LNV_R2D_PI - t;
        s = -1.0f;
    }
    x2 = t * t;
    return s * (1.0f + x2 * (-0.4999999f + x2 * (0.04166358f + x2 * (-0.00138537f + x2 * 0.00002315f))));
}

static bool r2d_p_fin(float v) { return isfinite(v) != 0; }

static bool r2d_p_range_ok(float lo, float hi, float min_v)
{
    return r2d_p_fin(lo) && r2d_p_fin(hi) && lo >= min_v && hi >= lo;
}

static bool r2d_p_validate_style(const LnvParticleStyle *s)
{
    if (s == NULL || s->size != (uint32_t)sizeof(LnvParticleStyle)) return false;
    if (!r2d_p_fin(s->rate) || s->rate < 0.0f) return false;
    if (!r2d_p_fin(s->area.x) || !r2d_p_fin(s->area.y) || !r2d_p_fin(s->area.w) || !r2d_p_fin(s->area.h) ||
        s->area.w < 0.0f || s->area.h < 0.0f) {
        return false;
    }
    if (!r2d_p_fin(s->life_min) || !r2d_p_fin(s->life_max) || s->life_min <= 0.0f || s->life_max < s->life_min) {
        return false;
    }
    if (!r2d_p_range_ok(s->speed_min, s->speed_max, 0.0f)) return false;
    if (!r2d_p_fin(s->angle) || !r2d_p_fin(s->spread) || s->spread < 0.0f || s->spread > LNV_R2D_TWO_PI + 1e-4f) {
        return false;
    }
    if (!r2d_p_fin(s->gravity.x) || !r2d_p_fin(s->gravity.y)) return false;
    if (!r2d_p_fin(s->drag) || s->drag < 0.0f || s->drag > 1.0f) return false;
    if (!r2d_p_fin(s->turbulence) || s->turbulence < 0.0f) return false;
    if (!r2d_p_fin(s->turbulence_size) || s->turbulence_size <= 0.0f) return false;
    if (!r2d_p_fin(s->home_time) || s->home_time < 0.0f) return false;
    if (!r2d_p_fin(s->spin_min) || !r2d_p_fin(s->spin_max) || s->spin_max < s->spin_min) return false;
    if (!r2d_p_fin(s->tumble_min) || !r2d_p_fin(s->tumble_max) || s->tumble_max < s->tumble_min) return false;
    if (s->look > LNV_PARTICLE_IMAGE) return false;
    if (s->look == LNV_PARTICLE_IMAGE && s->image.id == 0u) return false;
    if (s->blend >= LNV_R2D_BLEND_COUNT) return false;
    if (!r2d_p_range_ok(s->size_min, s->size_max, 0.0f)) return false;
    if (!r2d_p_fin(s->size_end) || s->size_end < 0.0f) return false;
    if (!r2d_p_fin(s->aspect) || s->aspect <= 0.0f) return false;
    if (!r2d_p_fin(s->streak) || s->streak < 0.0f) return false;
    if (!r2d_p_fin(s->fade_in) || s->fade_in < 0.0f || s->fade_in > 1.0f) return false;
    if (!r2d_p_fin(s->fade_out) || s->fade_out < 0.0f || s->fade_out > 1.0f) return false;
    if (s->color_count < 1u || s->color_count > LNV_PARTICLE_MAX_COLORS) return false;
    return true;
}

static void r2d_p_init_waves(LnvParticles *p, uint64_t seed)
{
    static const float freqs[3] = {1.0f, 1.73f, 2.51f};
    static const float amps[3] = {0.55f, 0.30f, 0.15f};
    static const float omegas[3] = {0.35f, -0.53f, 0.77f};
    uint64_t st = (seed == 0u ? R2D_P_DEFAULT_SEED : seed) ^ 0xA5A55A5AF0F00F0FULL;
    float base_ang = r2d_p_rng_f01(&st) * LNV_R2D_TWO_PI;
    int j;
    for (j = 0; j < 3; ++j) {
        float ang = base_ang + (float)j * 2.0943951f + (r2d_p_rng_f01(&st) - 0.5f) * 0.5f;
        float k = freqs[j] * LNV_R2D_TWO_PI;
        p->waves[j].kx = cosf(ang) * k;
        p->waves[j].ky = sinf(ang) * k;
        p->waves[j].omega = omegas[j];
        p->waves[j].phase = r2d_p_rng_f01(&st) * LNV_R2D_TWO_PI;
        p->waves[j].amp = amps[j] / freqs[j];
    }
}

static void r2d_p_sample_pos(const LnvParticleStyle *s, LnvVec2 offset, uint64_t *rng, float *ox, float *oy)
{
    float x = s->area.x + offset.x;
    float y = s->area.y + offset.y;
    float w = s->area.w;
    float h = s->area.h;
    if (s->ellipse) {
        float cx = x + 0.5f * w;
        float cy = y + 0.5f * h;
        float rx = 0.5f * w;
        float ry = 0.5f * h;
        if (s->edge) {
            if (rx <= 0.0f && ry <= 0.0f) {
                *ox = cx;
                *oy = cy;
            } else if (rx <= 0.0f) {
                *ox = cx;
                *oy = cy + (2.0f * r2d_p_rng_f01(rng) - 1.0f) * ry;
            } else if (ry <= 0.0f) {
                *ox = cx + (2.0f * r2d_p_rng_f01(rng) - 1.0f) * rx;
                *oy = cy;
            } else {
                float max_r = rx > ry ? rx : ry;
                float th = 0.0f;
                int tries;
                for (tries = 0; tries < 16; ++tries) {
                    float cand = r2d_p_rng_f01(rng) * LNV_R2D_TWO_PI;
                    float ds = hypotf(rx * sinf(cand), ry * cosf(cand));
                    th = cand;
                    if (r2d_p_rng_f01(rng) * max_r <= ds) break;
                }
                *ox = cx + rx * cosf(th);
                *oy = cy + ry * sinf(th);
            }
        } else {
            float th = r2d_p_rng_f01(rng) * LNV_R2D_TWO_PI;
            float r = sqrtf(r2d_p_rng_f01(rng));
            *ox = cx + rx * r * cosf(th);
            *oy = cy + ry * r * sinf(th);
        }
        return;
    }
    if (s->edge) {
        float perim = 2.0f * (w + h);
        if (perim <= 0.0f) {
            *ox = x;
            *oy = y;
        } else {
            float d = r2d_p_rng_f01(rng) * perim;
            if (d < w) {
                *ox = x + d;
                *oy = y;
            } else if (d < w + h) {
                *ox = x + w;
                *oy = y + (d - w);
            } else if (d < 2.0f * w + h) {
                *ox = x + w - (d - w - h);
                *oy = y + h;
            } else {
                *ox = x;
                *oy = y + h - (d - 2.0f * w - h);
            }
        }
        return;
    }
    *ox = x + r2d_p_rng_f01(rng) * w;
    *oy = y + r2d_p_rng_f01(rng) * h;
}

static void r2d_p_spawn_one(LnvParticles *p, LnvVec2 offset, LnvParticleItem_ *out)
{
    const LnvParticleStyle *s = &p->style;
    float speed = r2d_p_rng_range(&p->rng, s->speed_min, s->speed_max);
    float dir = s->angle + (r2d_p_rng_f01(&p->rng) - 0.5f) * s->spread;
    memset(out, 0, sizeof(*out));
    r2d_p_sample_pos(s, offset, &p->rng, &out->x, &out->y);
    out->vx = cosf(dir) * speed;
    out->vy = sinf(dir) * speed;
    out->life = r2d_p_rng_range(&p->rng, s->life_min, s->life_max);
    out->size0 = r2d_p_rng_range(&p->rng, s->size_min, s->size_max);
    out->spin = r2d_p_rng_range(&p->rng, s->spin_min, s->spin_max);
    out->tumble = r2d_p_rng_range(&p->rng, s->tumble_min, s->tumble_max);
    out->rot = s->along ? atan2f(out->vy, out->vx) : 0.0f;
    out->color_t = 1.0f;
    if (s->colors_over_life || s->color_count == 1u) {
        out->color = s->colors[0];
    } else {
        out->color = s->colors[(uint32_t)(r2d_p_rng_u64(&p->rng) % (uint64_t)s->color_count)];
    }
    out->color0 = out->color;
}

typedef struct R2dPStepCfg_ {
    float kx[3], ky[3];
    float ax_c[3], ay_c[3];
    float ph[3];
    float omega;
    float spring_exp;
    float spring_u;
    float inv_home_time;
    bool turb_active;
    bool spring_active;
} R2dPStepCfg_;

static void r2d_p_prepare_step(const LnvParticles *p, double t, float dt, R2dPStepCfg_ *out)
{
    const LnvParticleStyle *s = &p->style;
    out->turb_active = s->turbulence > 0.0f;
    if (out->turb_active) {
        float inv_sz = 1.0f / s->turbulence_size;
        float tf = (float)t;
        int j;
        for (j = 0; j < 3; ++j) {
            const LnvParticleWave_ *w = &p->waves[j];
            out->kx[j] = w->kx * inv_sz;
            out->ky[j] = w->ky * inv_sz;
            out->ax_c[j] = w->amp * w->ky * s->turbulence * 0.15915494309189533577f;
            out->ay_c[j] = -w->amp * w->kx * s->turbulence * 0.15915494309189533577f;
            out->ph[j] = w->omega * tf + w->phase;
        }
    }
    out->spring_active = p->has_homes && s->home_time > 0.0f;
    if (out->spring_active) {
        out->inv_home_time = 1.0f / s->home_time;
        out->omega = R2D_P_HOME_Z * out->inv_home_time;
        out->spring_u = out->omega * dt;
        out->spring_exp = expf(-out->spring_u);
    } else {
        out->inv_home_time = 0.0f;
        out->omega = 0.0f;
        out->spring_u = 0.0f;
        out->spring_exp = 1.0f;
    }
}

static bool r2d_p_step_one(const LnvParticles *p, const R2dPStepCfg_ *cfg, float dt, float drag_mul, LnvParticleItem_ *pt)
{
    const LnvParticleStyle *s = &p->style;
    float ax = s->gravity.x;
    float ay = s->gravity.y;
    uint32_t fi;

    if (!p->has_homes) {
        pt->age += dt;
        if (pt->age >= pt->life) return false;
    }

    for (fi = 0u; fi < p->force_count; ++fi) {
        const LnvParticleForce *f = &p->forces[fi];
        float dx = pt->x - f->at.x;
        float dy = pt->y - f->at.y;
        float d2 = dx * dx + dy * dy;
        float r2 = f->radius * f->radius;
        if (d2 < r2 && d2 > 1e-12f) {
            float d = sqrtf(d2);
            float inv_d = 1.0f / d;
            float falloff = 1.0f - d / f->radius;
            float ux = dx * inv_d;
            float uy = dy * inv_d;
            ax += (ux * f->push - uy * f->swirl) * falloff;
            ay += (uy * f->push + ux * f->swirl) * falloff;
        }
    }

    if (cfg->turb_active) {
        float c0 = r2d_p_fast_cos(cfg->kx[0] * pt->x + cfg->ky[0] * pt->y + cfg->ph[0]);
        float c1 = r2d_p_fast_cos(cfg->kx[1] * pt->x + cfg->ky[1] * pt->y + cfg->ph[1]);
        float c2 = r2d_p_fast_cos(cfg->kx[2] * pt->x + cfg->ky[2] * pt->y + cfg->ph[2]);
        ax += cfg->ax_c[0] * c0 + cfg->ax_c[1] * c1 + cfg->ax_c[2] * c2;
        ay += cfg->ay_c[0] * c0 + cfg->ay_c[1] * c1 + cfg->ay_c[2] * c2;
    }

    pt->vx = (pt->vx + ax * dt) * drag_mul;
    pt->vy = (pt->vy + ay * dt) * drag_mul;

    if (cfg->spring_active) {
        /* Exact critically damped spring propagator: unconditionally stable for any home_time and dt. */
        float dx = pt->x - pt->hx;
        float dy = pt->y - pt->hy;
        float cx = pt->vx + cfg->omega * dx;
        float cy = pt->vy + cfg->omega * dy;
        float ndx = cfg->spring_exp * (dx + cx * dt);
        float ndy = cfg->spring_exp * (dy + cy * dt);
        pt->vx = cfg->spring_exp * (pt->vx - cx * cfg->spring_u);
        pt->vy = cfg->spring_exp * (pt->vy - cy * cfg->spring_u);
        if (ax == 0.0f && ay == 0.0f && ndx * ndx + ndy * ndy < 1e-4f && pt->vx * pt->vx + pt->vy * pt->vy < 1e-2f) {
            pt->x = pt->hx;
            pt->y = pt->hy;
            pt->vx = 0.0f;
            pt->vy = 0.0f;
        } else {
            pt->x = pt->hx + ndx;
            pt->y = pt->hy + ndy;
        }
        if (pt->color_t < 1.0f) {
            pt->color_t += dt * cfg->inv_home_time;
            if (pt->color_t >= 1.0f) pt->color_t = 1.0f;
        }
    } else {
        pt->x += pt->vx * dt;
        pt->y += pt->vy * dt;
    }

    if (!r2d_p_fin(pt->vx) || !r2d_p_fin(pt->vy) || !(pt->x * pt->x + pt->y * pt->y <= R2D_P_MAX_DIST2)) {
        return false;
    }

    if (s->along) {
        if (pt->vx * pt->vx + pt->vy * pt->vy > 1e-8f) {
            pt->rot = atan2f(pt->vy, pt->vx);
        }
    } else {
        pt->rot += pt->spin * dt;
    }
    pt->tumble_phase += pt->tumble * dt;
    return true;
}

static uint8_t r2d_p_lerp_u8(uint8_t a, uint8_t b, float t)
{
    int v = (int)floorf((float)a + ((float)b - (float)a) * t + 0.5f);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (uint8_t)v;
}

static LnvColor8 r2d_p_lerp_color(LnvColor8 a, LnvColor8 b, float t)
{
    LnvColor8 c;
    c.r = r2d_p_lerp_u8(a.r, b.r, t);
    c.g = r2d_p_lerp_u8(a.g, b.g, t);
    c.b = r2d_p_lerp_u8(a.b, b.b, t);
    c.a = r2d_p_lerp_u8(a.a, b.a, t);
    return c;
}

static LnvColor8 r2d_p_eval_color(const LnvParticles *p, const LnvParticleItem_ *pt, float u)
{
    const LnvParticleStyle *s = &p->style;
    LnvColor8 c;
    float alpha = 1.0f;
    if (p->has_homes) {
        if (pt->color_t >= 1.0f) return pt->color;
        if (pt->color_t <= 0.0f) return pt->color0;
        return r2d_p_lerp_color(pt->color0, pt->color, pt->color_t);
    }
    c = pt->color;
    if (s->colors_over_life && s->color_count > 1u) {
        float pos = u * (float)(s->color_count - 1u);
        uint32_t idx = (uint32_t)pos;
        float frac;
        if (idx >= s->color_count - 1u) {
            idx = s->color_count - 2u;
            frac = 1.0f;
        } else {
            frac = pos - (float)idx;
        }
        c = r2d_p_lerp_color(s->colors[idx], s->colors[idx + 1u], frac);
    }
    if (s->fade_in > 0.0f && u < s->fade_in) {
        float a = u / s->fade_in;
        if (a < alpha) alpha = a;
    }
    if (s->fade_out > 0.0f && (1.0f - u) < s->fade_out) {
        float a = (1.0f - u) / s->fade_out;
        if (a < alpha) alpha = a;
    }
    if (alpha < 1.0f) {
        int ia = (int)floorf((float)c.a * alpha + 0.5f);
        if (ia < 0) ia = 0;
        if (ia > 255) ia = 255;
        c.a = (uint8_t)ia;
    }
    return c;
}

LnvResult lnv_particles_create(LnvContext *ctx, uint32_t capacity, uint64_t seed,
                               const LnvParticleStyle *style, LnvParticles **out)
{
    const LnvAllocator *alloc;
    LnvParticles *p;
    size_t items_bytes = 0u;
    if (out != NULL) *out = NULL;
    if (ctx == NULL || out == NULL || capacity < 1u || capacity > LNV_PARTICLES_MAX || !r2d_p_validate_style(style)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_mul_overflow_size((size_t)capacity, sizeof(LnvParticleItem_), &items_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    alloc = lnv_context_allocator(ctx);
    p = (LnvParticles *)lnv_alloc(alloc, sizeof(LnvParticles), LNV_R2D_ALIGNOF(LnvParticles));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(p, 0, sizeof(*p));
    p->items = (LnvParticleItem_ *)lnv_alloc(alloc, items_bytes, LNV_R2D_ALIGNOF(LnvParticleItem_));
    if (p->items == NULL) {
        lnv_free(alloc, p, sizeof(LnvParticles), LNV_R2D_ALIGNOF(LnvParticles));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    p->alloc = alloc;
    p->style = *style;
    p->capacity = capacity;
    p->rng = (seed == 0u) ? R2D_P_DEFAULT_SEED : seed;
    p->emitting = true;
    r2d_p_init_waves(p, seed);
    *out = p;
    return LNV_OK;
}

void lnv_particles_destroy(LnvParticles *p)
{
    if (p == NULL) return;
    if (p->items != NULL) {
        lnv_free(p->alloc, p->items, (size_t)p->capacity * sizeof(LnvParticleItem_), LNV_R2D_ALIGNOF(LnvParticleItem_));
    }
    lnv_free(p->alloc, p, sizeof(LnvParticles), LNV_R2D_ALIGNOF(LnvParticles));
}

LnvResult lnv_particles_set_style(LnvParticles *p, const LnvParticleStyle *style)
{
    if (p == NULL || !r2d_p_validate_style(style)) return LNV_ERR_INVALID_ARGUMENT;
    p->style = *style;
    return LNV_OK;
}

const LnvParticleStyle *lnv_particles_style(const LnvParticles *p)
{
    return p != NULL ? &p->style : NULL;
}

void lnv_particles_set_emitting(LnvParticles *p, bool emitting)
{
    if (p == NULL) return;
    p->emitting = emitting;
}

uint32_t lnv_particles_burst(LnvParticles *p, LnvVec2 at, uint32_t count)
{
    uint32_t room, n, i;
    if (p == NULL || p->has_homes || count == 0u || !r2d_p_fin(at.x) || !r2d_p_fin(at.y)) return 0u;
    room = p->capacity - p->count;
    n = count < room ? count : room;
    for (i = 0u; i < n; ++i) {
        r2d_p_spawn_one(p, at, &p->items[p->count++]);
    }
    return n;
}

void lnv_particles_kick(LnvParticles *p, LnvVec2 from, float speed)
{
    uint32_t i;
    if (p == NULL || !r2d_p_fin(from.x) || !r2d_p_fin(from.y) || !r2d_p_fin(speed) || speed == 0.0f) return;
    for (i = 0u; i < p->count; ++i) {
        LnvParticleItem_ *pt = &p->items[i];
        float dx = pt->x - from.x;
        float dy = pt->y - from.y;
        float d2 = dx * dx + dy * dy;
        float ux, uy;
        if (d2 > 1e-12f) {
            float inv_d = 1.0f / sqrtf(d2);
            ux = dx * inv_d;
            uy = dy * inv_d;
        } else {
            float ang = r2d_p_rng_f01(&p->rng) * LNV_R2D_TWO_PI;
            ux = cosf(ang);
            uy = sinf(ang);
        }
        pt->vx += ux * speed;
        pt->vy += uy * speed;
    }
}

void lnv_particles_clear(LnvParticles *p)
{
    if (p == NULL) return;
    p->count = 0u;
    p->emit_accum = 0.0f;
    p->has_homes = false;
}

LnvResult lnv_particles_set_forces(LnvParticles *p, const LnvParticleForce *forces, uint32_t count)
{
    uint32_t i;
    if (p == NULL || count > LNV_PARTICLE_MAX_FORCES || (count > 0u && forces == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < count; ++i) {
        const LnvParticleForce *f = &forces[i];
        if (!r2d_p_fin(f->at.x) || !r2d_p_fin(f->at.y) || !r2d_p_fin(f->radius) || f->radius <= 0.0f ||
            !r2d_p_fin(f->push) || !r2d_p_fin(f->swirl)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (count > 0u) {
        memcpy(p->forces, forces, (size_t)count * sizeof(LnvParticleForce));
    }
    p->force_count = count;
    return LNV_OK;
}

LnvResult lnv_particles_set_homes(LnvParticles *p, const LnvParticleHome *homes, uint32_t count)
{
    uint32_t i, old_count;
    if (p == NULL || (count > 0u && homes == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (count > p->capacity) return LNV_ERR_LIMIT_EXCEEDED;
    for (i = 0u; i < count; ++i) {
        if (!r2d_p_fin(homes[i].at.x) || !r2d_p_fin(homes[i].at.y)) return LNV_ERR_INVALID_ARGUMENT;
    }
    if (count == 0u) {
        lnv_particles_clear(p);
        return LNV_OK;
    }

    old_count = p->count;
    if (old_count == 0u) {
        const LnvParticleStyle *s = &p->style;
        for (i = 0u; i < count; ++i) {
            LnvParticleItem_ *pt = &p->items[i];
            memset(pt, 0, sizeof(*pt));
            pt->x = pt->hx = homes[i].at.x;
            pt->y = pt->hy = homes[i].at.y;
            pt->size0 = r2d_p_rng_range(&p->rng, s->size_min, s->size_max);
            pt->spin = r2d_p_rng_range(&p->rng, s->spin_min, s->spin_max);
            pt->tumble = r2d_p_rng_range(&p->rng, s->tumble_min, s->tumble_max);
            pt->color = pt->color0 = homes[i].color;
            pt->color_t = 1.0f;
        }
        p->count = count;
    } else {
        /* Copy extra particles from k % old_count before overwriting [0..old_count) homes. */
        uint32_t new_count = count > old_count ? count : old_count;
        float ct = p->style.home_time > 0.0f ? 0.0f : 1.0f;
        for (i = old_count; i < new_count; ++i) {
            const LnvParticleItem_ *src = &p->items[i % old_count];
            float u = src->life > 0.0f ? lnv_clampf(src->age / src->life, 0.0f, 1.0f) : 1.0f;
            LnvColor8 cur_col = r2d_p_eval_color(p, src, u);
            LnvParticleItem_ *dst = &p->items[i];
            *dst = *src;
            dst->hx = homes[i].at.x;
            dst->hy = homes[i].at.y;
            dst->color0 = cur_col;
            dst->color = homes[i].color;
            dst->color_t = ct;
        }
        for (i = 0u; i < old_count; ++i) {
            LnvParticleItem_ *pt = &p->items[i];
            float u = pt->life > 0.0f ? lnv_clampf(pt->age / pt->life, 0.0f, 1.0f) : 1.0f;
            const LnvParticleHome *hm = &homes[i % count];
            pt->color0 = r2d_p_eval_color(p, pt, u);
            pt->hx = hm->at.x;
            pt->hy = hm->at.y;
            pt->color = hm->color;
            pt->color_t = ct;
        }
        p->count = new_count;
    }
    p->has_homes = true;
    p->emit_accum = 0.0f;
    return LNV_OK;
}

void lnv_particles_advance(LnvParticles *p, int64_t dt_ns)
{
    double dt_s;
    uint32_t steps, st;
    float step, drag_mul;
    const LnvParticleStyle *s;

    if (p == NULL || dt_ns <= 0) return;
    s = &p->style;
    dt_s = (double)dt_ns * 1e-9;
    if (dt_s > 60.0) dt_s = 60.0;
    steps = (uint32_t)ceil(dt_s * 60.0);
    if (steps < 1u) steps = 1u;
    step = (float)(dt_s / (double)steps);
    drag_mul = (s->drag <= 0.0f) ? 1.0f : (s->drag >= 1.0f ? 0.0f : powf(1.0f - s->drag, step));

    for (st = 0u; st < steps; ++st) {
        R2dPStepCfg_ cfg;
        uint32_t i, w = 0u;
        r2d_p_prepare_step(p, p->time_s, step, &cfg);
        for (i = 0u; i < p->count; ++i) {
            if (r2d_p_step_one(p, &cfg, step, drag_mul, &p->items[i])) {
                if (w != i) p->items[w] = p->items[i];
                w++;
            }
        }
        p->count = w;

        if (!p->has_homes && p->emitting && s->rate > 0.0f) {
            uint32_t want, k;
            p->emit_accum += s->rate * step;
            want = (uint32_t)floorf(p->emit_accum);
            p->emit_accum -= (float)want;
            for (k = 0u; k < want && p->count < p->capacity; ++k) {
                LnvParticleItem_ pt;
                float frac = ((float)k + r2d_p_rng_f01(&p->rng)) / (float)want;
                float rem = (1.0f - frac) * step;
                float rem_drag = (s->drag <= 0.0f) ? 1.0f : (s->drag >= 1.0f ? 0.0f : powf(1.0f - s->drag, rem));
                r2d_p_spawn_one(p, lnv_vec2(0.0f, 0.0f), &pt);
                if (rem <= 0.0f || r2d_p_step_one(p, &cfg, rem, rem_drag, &pt)) {
                    p->items[p->count++] = pt;
                }
            }
        }
        p->time_s += (double)step;
    }
}

void lnv_particles_draw(const LnvParticles *p, LnvCanvas *canvas, LnvVec2 origin)
{
    const LnvParticleStyle *s;
    bool pushed_blend = false, pushed_snap = false;
    uint32_t i;

    if (p == NULL || canvas == NULL || p->count == 0u || !lnv_r2d_canvas_usable_(canvas)) return;
    if (!r2d_p_fin(origin.x) || !r2d_p_fin(origin.y)) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "lnv_particles_draw: non-finite origin");
        return;
    }
    if (canvas->scissor_empty || canvas->opacity <= 0.0f) return;

    s = &p->style;
    if (canvas->blend != s->blend) {
        lnv_canvas_push_blend(canvas, s->blend);
        pushed_blend = true;
    }
    if (canvas->snapping) {
        lnv_canvas_push_snapping(canvas, false);
        pushed_snap = true;
    }

    for (i = 0u; i < p->count && lnv_r2d_canvas_usable_(canvas); ++i) {
        const LnvParticleItem_ *pt = &p->items[i];
        float u = p->has_homes ? 0.0f : (pt->life > 0.0f ? lnv_clampf(pt->age / pt->life, 0.0f, 1.0f) : 1.0f);
        float w = p->has_homes ? pt->size0 : (pt->size0 * (1.0f + (s->size_end - 1.0f) * u));
        LnvColor8 col;
        float px, py;

        if (!(w > 0.0f)) continue;
        col = r2d_p_eval_color(p, pt, u);
        if (col.a == 0u) continue;

        px = pt->x + origin.x;
        py = pt->y + origin.y;

        if (s->look == LNV_PARTICLE_DISC) {
            float r = 0.5f * w;
            LnvRect rc = lnv_rect(px - r, py - r, w, w);
            if (lnv_r2d_canvas_shows_(canvas, rc)) {
                LnvPaint paint = lnv_paint_solid(col);
                lnv_canvas_fill_rounded_rect(canvas, rc, lnv_corner_radii(r), &paint);
            }
        } else if (s->look == LNV_PARTICLE_SOFT) {
            float r0 = 0.35f * w;
            float sigma = 0.175f * w;
            float ext = r0 + 3.0f * sigma;
            if (lnv_r2d_canvas_shows_(canvas, lnv_rect(px - ext, py - ext, 2.0f * ext, 2.0f * ext))) {
                float shift = 2.0f * w + 8.0f;
                LnvRect rc = lnv_rect(px - shift - r0, py - r0, 2.0f * r0, 2.0f * r0);
                LnvBoxShadow sh;
                sh.offset = lnv_vec2(shift, 0.0f);
                sh.blur = 2.0f * sigma;
                sh.spread = 0.0f;
                sh.color = col;
                lnv_canvas_draw_box_shadow(canvas, rc, lnv_corner_radii(r0), &sh);
            }
        } else if (s->look == LNV_PARTICLE_STREAK) {
            float tail_t = (!p->has_homes && pt->age < s->streak) ? pt->age : s->streak;
            LnvVec2 p1 = lnv_vec2(px, py);
            LnvVec2 p0 = lnv_vec2(px - pt->vx * tail_t, py - pt->vy * tail_t);
            float hw = 0.5f * w;
            float x0 = (p0.x < p1.x ? p0.x : p1.x) - hw;
            float y0 = (p0.y < p1.y ? p0.y : p1.y) - hw;
            float x1 = (p0.x > p1.x ? p0.x : p1.x) + hw;
            float y1 = (p0.y > p1.y ? p0.y : p1.y) + hw;
            if (lnv_r2d_canvas_shows_(canvas, lnv_rect(x0, y0, x1 - x0, y1 - y0))) {
                LnvStroke st;
                LnvPaint paint = lnv_paint_solid(col);
                st.width = w;
                st.align = LNV_STROKE_CENTER;
                st.cap = LNV_STROKE_CAP_ROUND;
                st.join = LNV_STROKE_JOIN_ROUND;
                st.miter_limit = 4.0f;
                lnv_canvas_stroke_line(canvas, p0, p1, &st, &paint);
            }
        } else {
            float rw = w * fabsf(cosf(pt->tumble_phase));
            float rh = w * s->aspect;
            if (rw < 1e-4f || rh < 1e-4f) continue;
            if (fabsf(pt->rot) > 1e-4f) {
                float he = 0.5f * hypotf(rw, rh);
                if (lnv_r2d_canvas_shows_(canvas, lnv_rect(px - he, py - he, 2.0f * he, 2.0f * he))) {
                    LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(px, py), lnv_mat3_rotate(pt->rot));
                    LnvRect rc = lnv_rect(-0.5f * rw, -0.5f * rh, rw, rh);
                    lnv_canvas_push_transform(canvas, &m);
                    if (s->look == LNV_PARTICLE_RECT) {
                        LnvPaint paint = lnv_paint_solid(col);
                        lnv_canvas_fill_rect(canvas, rc, &paint);
                    } else {
                        lnv_canvas_draw_image(canvas, s->image, NULL, rc, col, LNV_CANVAS_SAMPLING_LINEAR);
                    }
                    lnv_canvas_pop(canvas);
                }
            } else {
                LnvRect rc = lnv_rect(px - 0.5f * rw, py - 0.5f * rh, rw, rh);
                if (lnv_r2d_canvas_shows_(canvas, rc)) {
                    if (s->look == LNV_PARTICLE_RECT) {
                        LnvPaint paint = lnv_paint_solid(col);
                        lnv_canvas_fill_rect(canvas, rc, &paint);
                    } else {
                        lnv_canvas_draw_image(canvas, s->image, NULL, rc, col, LNV_CANVAS_SAMPLING_LINEAR);
                    }
                }
            }
        }
    }

    if (pushed_snap) lnv_canvas_pop(canvas);
    if (pushed_blend) lnv_canvas_pop(canvas);
}

uint32_t lnv_particles_count(const LnvParticles *p)
{
    return p != NULL ? p->count : 0u;
}

bool lnv_particles_at_rest(const LnvParticles *p)
{
    uint32_t i, fi;
    if (p == NULL) return true;
    if (!p->has_homes) return p->count == 0u && (!p->emitting || p->style.rate <= 0.0f);
    if (p->count == 0u) return true;
    if (p->style.gravity.x != 0.0f || p->style.gravity.y != 0.0f || p->style.turbulence > 0.0f) return false;
    for (i = 0u; i < p->count; ++i) {
        const LnvParticleItem_ *pt = &p->items[i];
        if (pt->vx != 0.0f || pt->vy != 0.0f) return false;
        if (p->style.home_time > 0.0f && (pt->x != pt->hx || pt->y != pt->hy || pt->color_t < 1.0f)) return false;
        for (fi = 0u; fi < p->force_count; ++fi) {
            const LnvParticleForce *f = &p->forces[fi];
            if (f->push != 0.0f || f->swirl != 0.0f) {
                float dx = pt->x - f->at.x;
                float dy = pt->y - f->at.y;
                if (dx * dx + dy * dy < f->radius * f->radius) return false;
            }
        }
    }
    return true;
}

bool lnv_particles_has_homes_(const LnvParticles *p)
{
    return p != NULL && p->has_homes;
}

void lnv_particles_snap_homes_(LnvParticles *p)
{
    uint32_t i;
    if (p == NULL || !p->has_homes) return;
    for (i = 0u; i < p->count; ++i) {
        LnvParticleItem_ *pt = &p->items[i];
        pt->x = pt->hx;
        pt->y = pt->hy;
        pt->vx = 0.0f;
        pt->vy = 0.0f;
        pt->color_t = 1.0f;
        pt->color0 = pt->color;
    }
}
