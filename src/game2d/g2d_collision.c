/*
 * Lunivect Game2D - deterministic 2D narrow-phase collision (AABB / Circle / ConvexPoly SAT),
 * point/ray queries, and uniform spatial hash grid broad-phase with DDA ray traversal
 * (T4-G2D-01, RFC-0020 §6).
 * SPDX-License-Identifier: MIT
 */
#include "g2d_internal.h"
#include "lunivect/core/overflow.h"

#include <float.h>

#define G2D_PI_F_ 3.14159265358979323846f

/* ==== Helpers ============================================================================ */

static bool g2d_vec2_finite_(LnvVec2 v)
{
    return isfinite(v.x) && isfinite(v.y);
}

static LnvVec2 g2d_rot_vec_(LnvVec2 v, float c, float s)
{
    return lnv_vec2(v.x * c - v.y * s, v.x * s + v.y * c);
}

static float g2d_cross2_(LnvVec2 a, LnvVec2 b)
{
    return a.x * b.y - a.y * b.x;
}

static bool g2d_shape_valid_(const LnvG2dShape *sh)
{
    if (sh == NULL) return false;
    switch (sh->kind) {
    case LNV_G2D_SHAPE_AABB:
        return isfinite(sh->u.aabb.half_extents.x) && isfinite(sh->u.aabb.half_extents.y) &&
               sh->u.aabb.half_extents.x > 0.0f && sh->u.aabb.half_extents.y > 0.0f;
    case LNV_G2D_SHAPE_CIRCLE:
        return isfinite(sh->u.circle.radius) && sh->u.circle.radius > 0.0f;
    case LNV_G2D_SHAPE_CONVEX_POLY:
        return sh->u.poly.count >= 3u && sh->u.poly.count <= LNV_G2D_MAX_POLY_VERTS;
    default:
        return false;
    }
}

static uint32_t g2d_shape_to_world_poly_(const LnvG2dShape *sh, LnvG2dTransform2D t,
                                         LnvVec2 out_verts[LNV_G2D_MAX_POLY_VERTS], LnvVec2 *out_center)
{
    if (sh->kind == LNV_G2D_SHAPE_AABB) {
        float hx = sh->u.aabb.half_extents.x;
        float hy = sh->u.aabb.half_extents.y;
        /* Strictly CCW in standard coordinates: (-hx,-hy) -> (hx,-hy) -> (hx,hy) -> (-hx,hy) */
        out_verts[0] = lnv_vec2(t.position.x - hx, t.position.y - hy);
        out_verts[1] = lnv_vec2(t.position.x + hx, t.position.y - hy);
        out_verts[2] = lnv_vec2(t.position.x + hx, t.position.y + hy);
        out_verts[3] = lnv_vec2(t.position.x - hx, t.position.y + hy);
        *out_center = t.position;
        return 4u;
    }
    {
        float c = cosf(t.rotation_rad);
        float s = sinf(t.rotation_rad);
        float sx = 0.0f, sy = 0.0f;
        uint32_t i, n = sh->u.poly.count;
        for (i = 0u; i < n; ++i) {
            LnvVec2 r = g2d_rot_vec_(sh->u.poly.verts[i], c, s);
            out_verts[i] = lnv_vec2(t.position.x + r.x, t.position.y + r.y);
            sx += out_verts[i].x;
            sy += out_verts[i].y;
        }
        *out_center = lnv_vec2(sx / (float)n, sy / (float)n);
        return n;
    }
}

/* ==== 1. Convex Polygon Constructor & Validation ========================================= */

LnvResult lnv_g2d_shape_convex_poly(const LnvVec2 *verts, uint32_t count, LnvG2dShape *out_shape)
{
    uint32_t i;
    float area2 = 0.0f;
    float total_turn = 0.0f;

    if (verts == NULL || out_shape == NULL || count < 3u || count > LNV_G2D_MAX_POLY_VERTS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    for (i = 0u; i < count; ++i) {
        if (!g2d_vec2_finite_(verts[i])) return LNV_ERR_INVALID_ARGUMENT;
    }

    for (i = 0u; i < count; ++i) {
        LnvVec2 a = verts[i];
        LnvVec2 b = verts[(i + 1u) % count];
        LnvVec2 c = verts[(i + 2u) % count];
        LnvVec2 e1 = lnv_vec2_sub(b, a);
        LnvVec2 e2 = lnv_vec2_sub(c, b);
        float len1 = lnv_vec2_length(e1);
        float len2 = lnv_vec2_length(e2);
        float cr = g2d_cross2_(e1, e2);
        float dt = lnv_vec2_dot(e1, e2);
        float turn;

        if (len1 < 1e-5f || len2 < 1e-5f) return LNV_ERR_INVALID_ARGUMENT;
        /* Strictly convex CCW requires strictly positive cross product at every corner. */
        if (cr <= 1e-5f * len1 * len2) return LNV_ERR_INVALID_ARGUMENT;
        turn = atan2f(cr, dt);
        if (turn <= 0.0f) return LNV_ERR_INVALID_ARGUMENT;
        total_turn += turn;
        area2 += g2d_cross2_(a, b);
    }

    if (area2 <= 1e-5f) return LNV_ERR_INVALID_ARGUMENT;
    /* Reject self-intersecting star polygons (winding > 1 revolution). */
    if (fabsf(total_turn - 2.0f * G2D_PI_F_) > 1e-2f) return LNV_ERR_INVALID_ARGUMENT;

    memset(out_shape, 0, sizeof(*out_shape));
    out_shape->kind = LNV_G2D_SHAPE_CONVEX_POLY;
    out_shape->u.poly.count = count;
    memcpy(out_shape->u.poly.verts, verts, (size_t)count * sizeof(LnvVec2));
    return LNV_OK;
}

/* ==== 2. Narrow-Phase Collision (SAT / Circle / AABB) ==================================== */

static bool g2d_collide_circle_circle_(LnvVec2 pa, float ra, LnvVec2 pb, float rb, LnvG2dManifold *out)
{
    LnvVec2 d = lnv_vec2_sub(pb, pa);
    float rsum = ra + rb;
    float dist2 = lnv_vec2_dot(d, d);
    if (dist2 > rsum * rsum) {
        if (out != NULL) memset(out, 0, sizeof(*out));
        return false;
    }
    if (out != NULL) {
        out->hit = true;
        if (dist2 < 1e-12f) {
            out->normal = lnv_vec2(1.0f, 0.0f);
            out->depth = rsum;
            out->contact = pa;
        } else {
            float dist = sqrtf(dist2);
            out->normal = lnv_vec2(d.x / dist, d.y / dist);
            out->depth = rsum - dist;
            if (out->depth < 0.0f) out->depth = 0.0f;
            out->contact = lnv_vec2_add(pa, lnv_vec2_scale(out->normal, ra - out->depth * 0.5f));
        }
    }
    return true;
}

static bool g2d_collide_aabb_aabb_(LnvVec2 pa, LnvVec2 ha, LnvVec2 pb, LnvVec2 hb, LnvG2dManifold *out)
{
    float dx = pb.x - pa.x;
    float dy = pb.y - pa.y;
    float ox = (ha.x + hb.x) - fabsf(dx);
    float oy = (ha.y + hb.y) - fabsf(dy);
    if (ox < 0.0f || oy < 0.0f) {
        if (out != NULL) memset(out, 0, sizeof(*out));
        return false;
    }
    if (out != NULL) {
        out->hit = true;
        if (ox <= oy) {
            float sx = dx < 0.0f ? -1.0f : 1.0f;
            out->normal = lnv_vec2(sx, 0.0f);
            out->depth = ox;
            out->contact = lnv_vec2(pa.x + sx * (ha.x - ox * 0.5f),
                                    0.5f * (lnv_maxf(pa.y - ha.y, pb.y - hb.y) + lnv_minf(pa.y + ha.y, pb.y + hb.y)));
        } else {
            float sy = dy < 0.0f ? -1.0f : 1.0f;
            out->normal = lnv_vec2(0.0f, sy);
            out->depth = oy;
            out->contact = lnv_vec2(0.5f * (lnv_maxf(pa.x - ha.x, pb.x - hb.x) + lnv_minf(pa.x + ha.x, pb.x + hb.x)),
                                    pa.y + sy * (ha.y - oy * 0.5f));
        }
    }
    return true;
}

static void g2d_project_poly_(const LnvVec2 *verts, uint32_t n, LnvVec2 axis, float *out_min, float *out_max)
{
    float mn = lnv_vec2_dot(verts[0], axis);
    float mx = mn;
    uint32_t i;
    for (i = 1u; i < n; ++i) {
        float p = lnv_vec2_dot(verts[i], axis);
        if (p < mn) mn = p;
        if (p > mx) mx = p;
    }
    *out_min = mn;
    *out_max = mx;
}

static bool g2d_sat_axes_(const LnvVec2 *va, uint32_t na, const LnvVec2 *vb, uint32_t nb,
                          const LnvVec2 *axis_verts, uint32_t axis_n,
                          float *best_overlap, LnvVec2 *best_axis)
{
    uint32_t i;
    for (i = 0u; i < axis_n; ++i) {
        LnvVec2 p0 = axis_verts[i];
        LnvVec2 p1 = axis_verts[(i + 1u) % axis_n];
        LnvVec2 edge = lnv_vec2_sub(p1, p0);
        /* Outward normal for CCW polygon is (edge.y, -edge.x). */
        LnvVec2 axis = lnv_vec2(edge.y, -edge.x);
        float len = lnv_vec2_length(axis);
        float min_a, max_a, min_b, max_b, overlap;
        if (len < 1e-6f) continue;
        axis.x /= len;
        axis.y /= len;
        g2d_project_poly_(va, na, axis, &min_a, &max_a);
        g2d_project_poly_(vb, nb, axis, &min_b, &max_b);
        overlap = lnv_minf(max_a, max_b) - lnv_maxf(min_a, min_b);
        if (overlap < 0.0f) return false;
        if (overlap < *best_overlap) {
            *best_overlap = overlap;
            *best_axis = axis;
        }
    }
    return true;
}

static bool g2d_collide_poly_poly_(const LnvG2dShape *a, LnvG2dTransform2D ta,
                                   const LnvG2dShape *b, LnvG2dTransform2D tb,
                                   LnvG2dManifold *out)
{
    LnvVec2 va[LNV_G2D_MAX_POLY_VERTS], vb[LNV_G2D_MAX_POLY_VERTS];
    LnvVec2 ca, cb, best_axis = lnv_vec2(1.0f, 0.0f);
    uint32_t na = g2d_shape_to_world_poly_(a, ta, va, &ca);
    uint32_t nb = g2d_shape_to_world_poly_(b, tb, vb, &cb);
    float best_overlap = FLT_MAX;

    if (!g2d_sat_axes_(va, na, vb, nb, va, na, &best_overlap, &best_axis) ||
        !g2d_sat_axes_(va, na, vb, nb, vb, nb, &best_overlap, &best_axis)) {
        if (out != NULL) memset(out, 0, sizeof(*out));
        return false;
    }

    if (lnv_vec2_dot(best_axis, lnv_vec2_sub(cb, ca)) < 0.0f) {
        best_axis.x = -best_axis.x;
        best_axis.y = -best_axis.y;
    }

    if (out != NULL) {
        /* Pick deepest support vertex of B along -normal and A along +normal, average for contact. */
        uint32_t i;
        LnvVec2 sup_a = va[0], sup_b = vb[0];
        float best_a = lnv_vec2_dot(va[0], best_axis);
        float best_b = lnv_vec2_dot(vb[0], best_axis);
        for (i = 1u; i < na; ++i) {
            float d = lnv_vec2_dot(va[i], best_axis);
            if (d > best_a) { best_a = d; sup_a = va[i]; }
        }
        for (i = 1u; i < nb; ++i) {
            float d = lnv_vec2_dot(vb[i], best_axis);
            if (d < best_b) { best_b = d; sup_b = vb[i]; }
        }
        out->hit = true;
        out->normal = best_axis;
        out->depth = best_overlap < 0.0f ? 0.0f : best_overlap;
        out->contact = lnv_vec2(0.5f * (sup_a.x + sup_b.x), 0.5f * (sup_a.y + sup_b.y));
    }
    return true;
}

static bool g2d_collide_circle_poly_(LnvVec2 center, float radius,
                                     const LnvG2dShape *poly_sh, LnvG2dTransform2D tp,
                                     LnvG2dManifold *out)
{
    LnvVec2 verts[LNV_G2D_MAX_POLY_VERTS];
    LnvVec2 poly_center;
    uint32_t n = g2d_shape_to_world_poly_(poly_sh, tp, verts, &poly_center);
    uint32_t i;
    bool inside = true;
    float best_sep = -FLT_MAX;
    LnvVec2 best_edge_normal = lnv_vec2(1.0f, 0.0f);
    float closest_d2 = FLT_MAX;
    LnvVec2 closest_pt = verts[0];
    LnvVec2 closest_edge_n = lnv_vec2(1.0f, 0.0f);

    for (i = 0u; i < n; ++i) {
        LnvVec2 p0 = verts[i];
        LnvVec2 p1 = verts[(i + 1u) % n];
        LnvVec2 e = lnv_vec2_sub(p1, p0);
        float elen2 = lnv_vec2_dot(e, e);
        float elen = sqrtf(elen2);
        LnvVec2 en = elen > 1e-6f ? lnv_vec2(e.y / elen, -e.x / elen) : lnv_vec2(1.0f, 0.0f);
        float sdist = lnv_vec2_dot(lnv_vec2_sub(center, p0), en);
        float t_proj, d2;
        LnvVec2 q, diff;

        if (sdist > 0.0f) inside = false;
        if (sdist > best_sep) {
            best_sep = sdist;
            best_edge_normal = en;
        }
        t_proj = elen2 > 1e-12f ? lnv_clampf(lnv_vec2_dot(lnv_vec2_sub(center, p0), e) / elen2, 0.0f, 1.0f) : 0.0f;
        q = lnv_vec2_add(p0, lnv_vec2_scale(e, t_proj));
        diff = lnv_vec2_sub(center, q);
        d2 = lnv_vec2_dot(diff, diff);
        if (d2 < closest_d2) {
            closest_d2 = d2;
            closest_pt = q;
            closest_edge_n = en;
        }
    }

    if (inside) {
        if (out != NULL) {
            out->hit = true;
            /* Outward edge normal points from poly toward circle, so A(circle)->B(poly) is -best_edge_normal. */
            out->normal = lnv_vec2(-best_edge_normal.x, -best_edge_normal.y);
            out->depth = radius - best_sep;
            if (out->depth < 0.0f) out->depth = 0.0f;
            out->contact = lnv_vec2_sub(center, lnv_vec2_scale(best_edge_normal, best_sep));
        }
        return true;
    }

    if (closest_d2 > radius * radius) {
        if (out != NULL) memset(out, 0, sizeof(*out));
        return false;
    }

    if (out != NULL) {
        float dist = sqrtf(closest_d2);
        out->hit = true;
        if (dist > 1e-6f) {
            /* A(circle) -> B(poly) points from center toward closest_pt. */
            out->normal = lnv_vec2((closest_pt.x - center.x) / dist, (closest_pt.y - center.y) / dist);
        } else {
            out->normal = lnv_vec2(-closest_edge_n.x, -closest_edge_n.y);
        }
        out->depth = radius - dist;
        if (out->depth < 0.0f) out->depth = 0.0f;
        out->contact = closest_pt;
    }
    return true;
}

bool lnv_g2d_collide(const LnvG2dShape *a, LnvG2dTransform2D ta,
                     const LnvG2dShape *b, LnvG2dTransform2D tb,
                     LnvG2dManifold *out_manifold)
{
    if (out_manifold != NULL) memset(out_manifold, 0, sizeof(*out_manifold));
    if (!g2d_shape_valid_(a) || !g2d_shape_valid_(b)) return false;

    if (a->kind == LNV_G2D_SHAPE_CIRCLE && b->kind == LNV_G2D_SHAPE_CIRCLE) {
        return g2d_collide_circle_circle_(ta.position, a->u.circle.radius,
                                          tb.position, b->u.circle.radius, out_manifold);
    }
    if (a->kind == LNV_G2D_SHAPE_AABB && b->kind == LNV_G2D_SHAPE_AABB) {
        return g2d_collide_aabb_aabb_(ta.position, a->u.aabb.half_extents,
                                      tb.position, b->u.aabb.half_extents, out_manifold);
    }
    if (a->kind == LNV_G2D_SHAPE_CIRCLE) {
        return g2d_collide_circle_poly_(ta.position, a->u.circle.radius, b, tb, out_manifold);
    }
    if (b->kind == LNV_G2D_SHAPE_CIRCLE) {
        bool hit = g2d_collide_circle_poly_(tb.position, b->u.circle.radius, a, ta, out_manifold);
        if (hit && out_manifold != NULL) {
            out_manifold->normal.x = -out_manifold->normal.x;
            out_manifold->normal.y = -out_manifold->normal.y;
        }
        return hit;
    }
    return g2d_collide_poly_poly_(a, ta, b, tb, out_manifold);
}

/* ==== 3. Point-In-Shape & Shape Raycast ================================================== */

bool lnv_g2d_point_in_shape(const LnvG2dShape *shape, LnvG2dTransform2D t, LnvVec2 pt)
{
    if (!g2d_shape_valid_(shape) || !g2d_vec2_finite_(pt)) return false;
    if (shape->kind == LNV_G2D_SHAPE_AABB) {
        return fabsf(pt.x - t.position.x) <= shape->u.aabb.half_extents.x &&
               fabsf(pt.y - t.position.y) <= shape->u.aabb.half_extents.y;
    }
    if (shape->kind == LNV_G2D_SHAPE_CIRCLE) {
        LnvVec2 d = lnv_vec2_sub(pt, t.position);
        float r = shape->u.circle.radius;
        return lnv_vec2_dot(d, d) <= r * r;
    }
    {
        LnvVec2 verts[LNV_G2D_MAX_POLY_VERTS], center;
        uint32_t i, n = g2d_shape_to_world_poly_(shape, t, verts, &center);
        for (i = 0u; i < n; ++i) {
            LnvVec2 p0 = verts[i];
            LnvVec2 p1 = verts[(i + 1u) % n];
            LnvVec2 e = lnv_vec2_sub(p1, p0);
            if (g2d_cross2_(e, lnv_vec2_sub(pt, p0)) < -1e-6f) return false;
        }
        return true;
    }
}

static bool g2d_ray_vs_rect_(LnvRect r, LnvVec2 orig, LnvVec2 dir, float max_dist, float *out_t, LnvVec2 *out_n)
{
    float tmin = 0.0f;
    float tmax = max_dist;
    LnvVec2 n = lnv_vec2(-dir.x, -dir.y);
    float rx0 = r.x, rx1 = r.x + r.w;
    float ry0 = r.y, ry1 = r.y + r.h;

    if (fabsf(dir.x) < 1e-8f) {
        if (orig.x < rx0 || orig.x > rx1) return false;
    } else {
        float inv = 1.0f / dir.x;
        float t0 = (rx0 - orig.x) * inv;
        float t1 = (rx1 - orig.x) * inv;
        LnvVec2 nx = lnv_vec2(-1.0f, 0.0f);
        if (t0 > t1) { float tmp = t0; t0 = t1; t1 = tmp; nx.x = 1.0f; }
        if (t0 > tmin) { tmin = t0; n = nx; }
        if (t1 < tmax) tmax = t1;
        if (tmin > tmax) return false;
    }

    if (fabsf(dir.y) < 1e-8f) {
        if (orig.y < ry0 || orig.y > ry1) return false;
    } else {
        float inv = 1.0f / dir.y;
        float t0 = (ry0 - orig.y) * inv;
        float t1 = (ry1 - orig.y) * inv;
        LnvVec2 ny = lnv_vec2(0.0f, -1.0f);
        if (t0 > t1) { float tmp = t0; t0 = t1; t1 = tmp; ny.y = 1.0f; }
        if (t0 > tmin) { tmin = t0; n = ny; }
        if (t1 < tmax) tmax = t1;
        if (tmin > tmax) return false;
    }

    if (out_t != NULL) *out_t = tmin;
    if (out_n != NULL) *out_n = n;
    return true;
}

bool lnv_g2d_raycast_shape(const LnvG2dShape *shape, LnvG2dTransform2D t,
                           LnvVec2 origin, LnvVec2 dir, float max_dist, LnvG2dRayHit *out_hit)
{
    float dlen;
    LnvVec2 d;

    if (out_hit != NULL) memset(out_hit, 0, sizeof(*out_hit));
    if (!g2d_shape_valid_(shape) || !g2d_vec2_finite_(origin) || !g2d_vec2_finite_(dir) || max_dist < 0.0f) {
        return false;
    }
    dlen = lnv_vec2_length(dir);
    if (dlen < 1e-6f) return false;
    d = lnv_vec2(dir.x / dlen, dir.y / dlen);

    if (shape->kind == LNV_G2D_SHAPE_AABB) {
        LnvRect r = lnv_rect(t.position.x - shape->u.aabb.half_extents.x,
                             t.position.y - shape->u.aabb.half_extents.y,
                             shape->u.aabb.half_extents.x * 2.0f,
                             shape->u.aabb.half_extents.y * 2.0f);
        float ht = 0.0f;
        LnvVec2 hn = lnv_vec2(0.0f, 0.0f);
        if (!g2d_ray_vs_rect_(r, origin, d, max_dist, &ht, &hn)) return false;
        if (out_hit != NULL) {
            out_hit->hit = true;
            out_hit->t = ht;
            out_hit->point = lnv_vec2_add(origin, lnv_vec2_scale(d, ht));
            out_hit->normal = hn;
        }
        return true;
    }

    if (shape->kind == LNV_G2D_SHAPE_CIRCLE) {
        LnvVec2 m = lnv_vec2_sub(origin, t.position);
        float r = shape->u.circle.radius;
        float b = lnv_vec2_dot(m, d);
        float c = lnv_vec2_dot(m, m) - r * r;
        float disc, ht;
        if (c <= 0.0f) {
            if (out_hit != NULL) {
                out_hit->hit = true;
                out_hit->t = 0.0f;
                out_hit->point = origin;
                out_hit->normal = lnv_vec2(-d.x, -d.y);
            }
            return true;
        }
        if (b > 0.0f) return false;
        disc = b * b - c;
        if (disc < 0.0f) return false;
        ht = -b - sqrtf(disc);
        if (ht < 0.0f) ht = 0.0f;
        if (ht > max_dist) return false;
        if (out_hit != NULL) {
            LnvVec2 pt = lnv_vec2_add(origin, lnv_vec2_scale(d, ht));
            LnvVec2 n = lnv_vec2_sub(pt, t.position);
            float nl = lnv_vec2_length(n);
            out_hit->hit = true;
            out_hit->t = ht;
            out_hit->point = pt;
            out_hit->normal = nl > 1e-6f ? lnv_vec2(n.x / nl, n.y / nl) : lnv_vec2(-d.x, -d.y);
        }
        return true;
    }

    /* Convex polygon: Cyrus-Beck slab clipping against all outward edge half-planes. */
    {
        LnvVec2 verts[LNV_G2D_MAX_POLY_VERTS], center;
        uint32_t i, n = g2d_shape_to_world_poly_(shape, t, verts, &center);
        float tmin = 0.0f;
        float tmax = max_dist;
        LnvVec2 hit_n = lnv_vec2(-d.x, -d.y);
        for (i = 0u; i < n; ++i) {
            LnvVec2 p0 = verts[i];
            LnvVec2 p1 = verts[(i + 1u) % n];
            LnvVec2 e = lnv_vec2_sub(p1, p0);
            float el = lnv_vec2_length(e);
            LnvVec2 en = el > 1e-6f ? lnv_vec2(e.y / el, -e.x / el) : lnv_vec2(1.0f, 0.0f);
            float num = lnv_vec2_dot(lnv_vec2_sub(p0, origin), en);
            float den = lnv_vec2_dot(d, en);
            if (fabsf(den) < 1e-8f) {
                if (num < 0.0f) return false; /* parallel and outside half-plane */
            } else {
                float u = num / den;
                if (den < 0.0f) {
                    /* Entering half-plane */
                    if (u > tmin) { tmin = u; hit_n = en; }
                } else {
                    /* Leaving half-plane */
                    if (u < tmax) tmax = u;
                }
                if (tmin > tmax) return false;
            }
        }
        if (out_hit != NULL) {
            out_hit->hit = true;
            out_hit->t = tmin;
            out_hit->point = lnv_vec2_add(origin, lnv_vec2_scale(d, tmin));
            out_hit->normal = hit_n;
        }
        return true;
    }
}

/* ==== 4. Uniform Spatial Hash Grid Broad-Phase (Zero Steady-State Alloc) ================= */

#define G2D_GRID_NONE_ UINT32_MAX

typedef struct GridBody_ {
    uint64_t body_id;
    LnvRect  aabb;
    uint32_t layer_mask;
    int32_t  min_cx, min_cy, max_cx, max_cy;
    bool     active;
    uint32_t next_free;
} GridBody_;

typedef struct GridCellNode_ {
    uint32_t body_idx;
    int32_t  cx;
    int32_t  cy;
    uint32_t next;
} GridCellNode_;

struct LnvG2dSpatialGrid {
    const LnvAllocator *alloc;
    float               cell_size;
    float               inv_cell_size;

    GridBody_          *bodies;
    uint32_t            body_cap;
    uint32_t            body_count;      /* allocated slots [0..body_count) */
    uint32_t            body_live;
    uint32_t            body_free_head;

    /* Open-addressing map: body_id -> body_idx + 1 (0 = empty, UINT32_MAX = tombstone) */
    uint64_t           *map_keys;
    uint32_t           *map_vals;
    uint32_t            map_cap;
    uint32_t            map_used;        /* live + tombstones */

    /* Spatial cell hash buckets */
    uint32_t           *buckets;
    uint32_t            bucket_count;

    /* Reusable pool of cell list nodes */
    GridCellNode_      *nodes;
    uint32_t            node_cap;
    uint32_t            node_count;
    uint32_t            node_free_head;
};

static uint32_t g2d_cell_hash_(int32_t cx, int32_t cy, uint32_t mask)
{
    uint64_t key = ((uint64_t)(uint32_t)cx << 32) | (uint64_t)(uint32_t)cy;
    return (uint32_t)(lnv_hash_u64(key) & (uint64_t)mask);
}

static int32_t g2d_cell_coord_(float v, float inv_cell)
{
    float f = floorf(v * inv_cell);
    if (f < -1e7f) return -10000000;
    if (f > 1e7f) return 10000000;
    return (int32_t)f;
}

static LnvResult g2d_grid_rehash_map_(LnvG2dSpatialGrid *g, uint32_t new_cap)
{
    uint64_t *nk = (uint64_t *)lnv_alloc_array(g->alloc, new_cap, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    uint32_t *nv = (uint32_t *)lnv_alloc_array(g->alloc, new_cap, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    uint32_t i, mask = new_cap - 1u;
    if (nk == NULL || nv == NULL) {
        if (nk != NULL) lnv_free(g->alloc, nk, (size_t)new_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        if (nv != NULL) lnv_free(g->alloc, nv, (size_t)new_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(nk, 0, (size_t)new_cap * sizeof(uint64_t));
    memset(nv, 0, (size_t)new_cap * sizeof(uint32_t));
    for (i = 0u; i < g->map_cap; ++i) {
        uint32_t v = g->map_vals[i];
        if (v != 0u && v != G2D_GRID_NONE_) {
            uint64_t k = g->map_keys[i];
            uint32_t pos = (uint32_t)(lnv_hash_u64(k) & (uint64_t)mask);
            while (nv[pos] != 0u) pos = (pos + 1u) & mask;
            nk[pos] = k;
            nv[pos] = v;
        }
    }
    if (g->map_keys != NULL) {
        lnv_free(g->alloc, g->map_keys, (size_t)g->map_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (g->map_vals != NULL) {
        lnv_free(g->alloc, g->map_vals, (size_t)g->map_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    g->map_keys = nk;
    g->map_vals = nv;
    g->map_cap = new_cap;
    g->map_used = g->body_live;
    return LNV_OK;
}

static uint32_t g2d_grid_find_body_(const LnvG2dSpatialGrid *g, uint64_t body_id)
{
    uint32_t mask, pos;
    if (g->map_cap == 0u) return G2D_GRID_NONE_;
    mask = g->map_cap - 1u;
    pos = (uint32_t)(lnv_hash_u64(body_id) & (uint64_t)mask);
    for (;;) {
        uint32_t v = g->map_vals[pos];
        if (v == 0u) return G2D_GRID_NONE_;
        if (v != G2D_GRID_NONE_ && g->map_keys[pos] == body_id) return v - 1u;
        pos = (pos + 1u) & mask;
    }
}

static LnvResult g2d_grid_alloc_node_(LnvG2dSpatialGrid *g, uint32_t *out_idx)
{
    if (g->node_free_head != G2D_GRID_NONE_) {
        uint32_t idx = g->node_free_head;
        g->node_free_head = g->nodes[idx].next;
        *out_idx = idx;
        return LNV_OK;
    }
    if (g->node_count == g->node_cap) {
        uint32_t new_cap = g->node_cap == 0u ? 512u : g->node_cap * 2u;
        GridCellNode_ *nn = (GridCellNode_ *)lnv_alloc_array(g->alloc, new_cap, sizeof(GridCellNode_),
                                                             LNV_ALIGNOF(GridCellNode_));
        if (nn == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (g->nodes != NULL) {
            memcpy(nn, g->nodes, (size_t)g->node_count * sizeof(GridCellNode_));
            lnv_free(g->alloc, g->nodes, (size_t)g->node_cap * sizeof(GridCellNode_), LNV_ALIGNOF(GridCellNode_));
        }
        g->nodes = nn;
        g->node_cap = new_cap;
    }
    *out_idx = g->node_count++;
    return LNV_OK;
}

static void g2d_grid_unlink_body_cells_(LnvG2dSpatialGrid *g, uint32_t body_idx)
{
    const GridBody_ *b = &g->bodies[body_idx];
    uint32_t mask = g->bucket_count - 1u;
    int32_t cy, cx;
    for (cy = b->min_cy; cy <= b->max_cy; ++cy) {
        for (cx = b->min_cx; cx <= b->max_cx; ++cx) {
            uint32_t bk = g2d_cell_hash_(cx, cy, mask);
            uint32_t *pp = &g->buckets[bk];
            while (*pp != G2D_GRID_NONE_) {
                uint32_t ni = *pp;
                if (g->nodes[ni].body_idx == body_idx && g->nodes[ni].cx == cx && g->nodes[ni].cy == cy) {
                    *pp = g->nodes[ni].next;
                    g->nodes[ni].next = g->node_free_head;
                    g->node_free_head = ni;
                    break;
                }
                pp = &g->nodes[ni].next;
            }
        }
    }
}

static LnvResult g2d_grid_link_body_cells_(LnvG2dSpatialGrid *g, uint32_t body_idx)
{
    const GridBody_ *b = &g->bodies[body_idx];
    uint32_t mask = g->bucket_count - 1u;
    int32_t cy, cx;
    for (cy = b->min_cy; cy <= b->max_cy; ++cy) {
        for (cx = b->min_cx; cx <= b->max_cx; ++cx) {
            uint32_t ni = 0u;
            uint32_t bk = g2d_cell_hash_(cx, cy, mask);
            LnvResult r = g2d_grid_alloc_node_(g, &ni);
            if (r != LNV_OK) {
                /* Roll back any partially linked cells for this body. */
                g2d_grid_unlink_body_cells_(g, body_idx);
                return r;
            }
            g->nodes[ni].body_idx = body_idx;
            g->nodes[ni].cx = cx;
            g->nodes[ni].cy = cy;
            g->nodes[ni].next = g->buckets[bk];
            g->buckets[bk] = ni;
        }
    }
    return LNV_OK;
}

LnvResult lnv_g2d_grid_create(LnvContext *ctx, const LnvG2dGridDesc *desc, LnvG2dSpatialGrid **out_grid)
{
    const LnvAllocator *alloc;
    LnvG2dSpatialGrid *g;
    uint32_t init_bodies, buckets, i;
    LnvResult r;

    if (out_grid != NULL) *out_grid = NULL;
    if (ctx == NULL || desc == NULL || out_grid == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->size != sizeof(LnvG2dGridDesc)) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(desc->cell_size) || desc->cell_size <= 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    buckets = desc->bucket_count == 0u ? 1024u : desc->bucket_count;
    if (!lnv_is_pow2_size(buckets)) return LNV_ERR_INVALID_ARGUMENT;
    init_bodies = desc->initial_bodies == 0u ? 256u : desc->initial_bodies;

    alloc = lnv_context_allocator(ctx);
    g = (LnvG2dSpatialGrid *)lnv_alloc(alloc, sizeof(LnvG2dSpatialGrid), LNV_ALIGNOF(LnvG2dSpatialGrid));
    if (g == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(g, 0, sizeof(*g));
    g->alloc = alloc;
    g->cell_size = desc->cell_size;
    g->inv_cell_size = 1.0f / desc->cell_size;
    g->body_free_head = G2D_GRID_NONE_;
    g->node_free_head = G2D_GRID_NONE_;
    g->bucket_count = buckets;

    g->buckets = (uint32_t *)lnv_alloc_array(alloc, buckets, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    g->bodies = (GridBody_ *)lnv_alloc_array(alloc, init_bodies, sizeof(GridBody_), LNV_ALIGNOF(GridBody_));
    g->node_cap = init_bodies * 4u;
    g->nodes = (GridCellNode_ *)lnv_alloc_array(alloc, g->node_cap, sizeof(GridCellNode_), LNV_ALIGNOF(GridCellNode_));
    if (g->buckets == NULL || g->bodies == NULL || g->nodes == NULL) {
        lnv_g2d_grid_destroy(g);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    g->body_cap = init_bodies;
    for (i = 0u; i < buckets; ++i) g->buckets[i] = G2D_GRID_NONE_;

    r = g2d_grid_rehash_map_(g, (uint32_t)lnv_next_pow2_size((size_t)init_bodies * 2u));
    if (r != LNV_OK) {
        lnv_g2d_grid_destroy(g);
        return r;
    }

    *out_grid = g;
    return LNV_OK;
}

void lnv_g2d_grid_destroy(LnvG2dSpatialGrid *grid)
{
    const LnvAllocator *alloc;
    if (grid == NULL) return;
    alloc = grid->alloc;
    if (grid->buckets != NULL) {
        lnv_free(alloc, grid->buckets, (size_t)grid->bucket_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (grid->bodies != NULL) {
        lnv_free(alloc, grid->bodies, (size_t)grid->body_cap * sizeof(GridBody_), LNV_ALIGNOF(GridBody_));
    }
    if (grid->nodes != NULL) {
        lnv_free(alloc, grid->nodes, (size_t)grid->node_cap * sizeof(GridCellNode_), LNV_ALIGNOF(GridCellNode_));
    }
    if (grid->map_keys != NULL) {
        lnv_free(alloc, grid->map_keys, (size_t)grid->map_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (grid->map_vals != NULL) {
        lnv_free(alloc, grid->map_vals, (size_t)grid->map_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    lnv_free(alloc, grid, sizeof(LnvG2dSpatialGrid), LNV_ALIGNOF(LnvG2dSpatialGrid));
}

LnvResult lnv_g2d_grid_upsert(LnvG2dSpatialGrid *grid, uint64_t body_id, LnvRect world_aabb,
                              uint32_t layer_mask)
{
    uint32_t idx;
    int32_t min_cx, min_cy, max_cx, max_cy;
    LnvResult r;

    if (grid == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(world_aabb.x) || !isfinite(world_aabb.y) ||
        !isfinite(world_aabb.w) || !isfinite(world_aabb.h) ||
        world_aabb.w < 0.0f || world_aabb.h < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    min_cx = g2d_cell_coord_(world_aabb.x, grid->inv_cell_size);
    min_cy = g2d_cell_coord_(world_aabb.y, grid->inv_cell_size);
    max_cx = g2d_cell_coord_(world_aabb.x + world_aabb.w, grid->inv_cell_size);
    max_cy = g2d_cell_coord_(world_aabb.y + world_aabb.h, grid->inv_cell_size);

    /* Guard against pathological AABBs spanning millions of cells. */
    if ((int64_t)(max_cx - min_cx + 1) * (int64_t)(max_cy - min_cy + 1) > 65536) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    idx = g2d_grid_find_body_(grid, body_id);
    if (idx != G2D_GRID_NONE_) {
        GridBody_ *b = &grid->bodies[idx];
        b->aabb = world_aabb;
        b->layer_mask = layer_mask;
        if (b->min_cx != min_cx || b->min_cy != min_cy || b->max_cx != max_cx || b->max_cy != max_cy) {
            g2d_grid_unlink_body_cells_(grid, idx);
            b->min_cx = min_cx;
            b->min_cy = min_cy;
            b->max_cx = max_cx;
            b->max_cy = max_cy;
            r = g2d_grid_link_body_cells_(grid, idx);
            if (r != LNV_OK) return r;
        }
        return LNV_OK;
    }

    if ((grid->map_used + 1u) * 2u >= grid->map_cap) {
        uint32_t new_mc = (grid->body_live + 1u) * 4u > grid->map_cap ? grid->map_cap * 2u : grid->map_cap;
        r = g2d_grid_rehash_map_(grid, new_mc);
        if (r != LNV_OK) return r;
    }

    if (grid->body_free_head != G2D_GRID_NONE_) {
        idx = grid->body_free_head;
        grid->body_free_head = grid->bodies[idx].next_free;
    } else {
        if (grid->body_count == grid->body_cap) {
            uint32_t new_cap = grid->body_cap * 2u;
            GridBody_ *nb = (GridBody_ *)lnv_alloc_array(grid->alloc, new_cap, sizeof(GridBody_), LNV_ALIGNOF(GridBody_));
            if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(nb, grid->bodies, (size_t)grid->body_count * sizeof(GridBody_));
            lnv_free(grid->alloc, grid->bodies, (size_t)grid->body_cap * sizeof(GridBody_), LNV_ALIGNOF(GridBody_));
            grid->bodies = nb;
            grid->body_cap = new_cap;
        }
        idx = grid->body_count++;
    }

    grid->bodies[idx].body_id = body_id;
    grid->bodies[idx].aabb = world_aabb;
    grid->bodies[idx].layer_mask = layer_mask;
    grid->bodies[idx].min_cx = min_cx;
    grid->bodies[idx].min_cy = min_cy;
    grid->bodies[idx].max_cx = max_cx;
    grid->bodies[idx].max_cy = max_cy;
    grid->bodies[idx].active = true;
    grid->bodies[idx].next_free = G2D_GRID_NONE_;

    r = g2d_grid_link_body_cells_(grid, idx);
    if (r != LNV_OK) {
        grid->bodies[idx].active = false;
        grid->bodies[idx].next_free = grid->body_free_head;
        grid->body_free_head = idx;
        return r;
    }

    {
        uint32_t mask = grid->map_cap - 1u;
        uint32_t pos = (uint32_t)(lnv_hash_u64(body_id) & (uint64_t)mask);
        while (grid->map_vals[pos] != 0u && grid->map_vals[pos] != G2D_GRID_NONE_) {
            pos = (pos + 1u) & mask;
        }
        if (grid->map_vals[pos] == 0u) grid->map_used += 1u;
        grid->map_keys[pos] = body_id;
        grid->map_vals[pos] = idx + 1u;
        grid->body_live += 1u;
    }
    return LNV_OK;
}

void lnv_g2d_grid_remove(LnvG2dSpatialGrid *grid, uint64_t body_id)
{
    uint32_t mask, pos;
    if (grid == NULL || grid->map_cap == 0u) return;
    mask = grid->map_cap - 1u;
    pos = (uint32_t)(lnv_hash_u64(body_id) & (uint64_t)mask);
    for (;;) {
        uint32_t v = grid->map_vals[pos];
        if (v == 0u) return;
        if (v != G2D_GRID_NONE_ && grid->map_keys[pos] == body_id) {
            uint32_t idx = v - 1u;
            g2d_grid_unlink_body_cells_(grid, idx);
            grid->bodies[idx].active = false;
            grid->bodies[idx].next_free = grid->body_free_head;
            grid->body_free_head = idx;
            grid->map_vals[pos] = G2D_GRID_NONE_; /* tombstone */
            grid->body_live -= 1u;
            return;
        }
        pos = (pos + 1u) & mask;
    }
}

void lnv_g2d_grid_clear(LnvG2dSpatialGrid *grid)
{
    uint32_t i;
    if (grid == NULL) return;
    for (i = 0u; i < grid->bucket_count; ++i) grid->buckets[i] = G2D_GRID_NONE_;
    memset(grid->map_vals, 0, (size_t)grid->map_cap * sizeof(uint32_t));
    grid->body_count = 0u;
    grid->body_live = 0u;
    grid->body_free_head = G2D_GRID_NONE_;
    grid->map_used = 0u;
    grid->node_count = 0u;
    grid->node_free_head = G2D_GRID_NONE_;
}

/* Stack-allocated const-safe deduplication set (zero heap allocation, falls back cleanly on >256 hits). */
#define G2D_SEEN_CAP_ 512u
typedef struct GridSeenSet_ {
    uint32_t slots[G2D_SEEN_CAP_]; /* stores body_idx + 1; 0 = empty */
    uint32_t count;
    bool     overflowed;
} GridSeenSet_;

static bool g2d_seen_insert_(GridSeenSet_ *s, uint32_t body_idx)
{
    uint32_t key = body_idx + 1u;
    uint32_t mask = G2D_SEEN_CAP_ - 1u;
    uint32_t pos = (uint32_t)(lnv_hash_u64((uint64_t)key) & (uint64_t)mask);
    if (s->count >= G2D_SEEN_CAP_ / 2u) {
        s->overflowed = true;
        return false;
    }
    for (;;) {
        uint32_t cur = s->slots[pos];
        if (cur == key) return false;
        if (cur == 0u) {
            s->slots[pos] = key;
            s->count += 1u;
            return true;
        }
        pos = (pos + 1u) & mask;
    }
}

static bool g2d_rect_overlaps_(LnvRect a, LnvRect b)
{
    return !(a.x + a.w < b.x || b.x + b.w < a.x || a.y + a.h < b.y || b.y + b.h < a.y);
}

static bool g2d_rect_has_pt_(LnvRect r, LnvVec2 pt)
{
    return pt.x >= r.x && pt.x <= r.x + r.w && pt.y >= r.y && pt.y <= r.y + r.h;
}

uint32_t lnv_g2d_grid_query_aabb(const LnvG2dSpatialGrid *grid, LnvRect aabb, uint32_t layer_mask,
                                 uint64_t *out_ids, uint32_t max_ids)
{
    GridSeenSet_ seen;
    int32_t min_cx, min_cy, max_cx, max_cy, cy, cx;
    uint32_t mask, total = 0u, i;

    if (grid == NULL || grid->body_live == 0u) return 0u;
    if (!isfinite(aabb.x) || !isfinite(aabb.y) || aabb.w < 0.0f || aabb.h < 0.0f) return 0u;

    min_cx = g2d_cell_coord_(aabb.x, grid->inv_cell_size);
    min_cy = g2d_cell_coord_(aabb.y, grid->inv_cell_size);
    max_cx = g2d_cell_coord_(aabb.x + aabb.w, grid->inv_cell_size);
    max_cy = g2d_cell_coord_(aabb.y + aabb.h, grid->inv_cell_size);

    /* If query spans more cells than live bodies, direct body scan is faster and exact. */
    if ((int64_t)(max_cx - min_cx + 1) * (int64_t)(max_cy - min_cy + 1) > (int64_t)grid->body_live) {
        goto fallback_scan;
    }

    memset(&seen, 0, sizeof(seen));
    mask = grid->bucket_count - 1u;
    for (cy = min_cy; cy <= max_cy; ++cy) {
        for (cx = min_cx; cx <= max_cx; ++cx) {
            uint32_t ni = grid->buckets[g2d_cell_hash_(cx, cy, mask)];
            while (ni != G2D_GRID_NONE_) {
                const GridCellNode_ *nd = &grid->nodes[ni];
                if (nd->cx == cx && nd->cy == cy) {
                    const GridBody_ *b = &grid->bodies[nd->body_idx];
                    if (b->active &&
                        (layer_mask == 0u || (b->layer_mask & layer_mask) != 0u) &&
                        g2d_rect_overlaps_(b->aabb, aabb)) {
                        if (g2d_seen_insert_(&seen, nd->body_idx)) {
                            if (out_ids != NULL && total < max_ids) out_ids[total] = b->body_id;
                            ++total;
                        } else if (seen.overflowed) {
                            goto fallback_scan;
                        }
                    }
                }
                ni = nd->next;
            }
        }
    }
    return total;

fallback_scan:
    total = 0u;
    for (i = 0u; i < grid->body_count; ++i) {
        const GridBody_ *b = &grid->bodies[i];
        if (!b->active) continue;
        if (layer_mask != 0u && (b->layer_mask & layer_mask) == 0u) continue;
        if (!g2d_rect_overlaps_(b->aabb, aabb)) continue;
        if (out_ids != NULL && total < max_ids) out_ids[total] = b->body_id;
        ++total;
    }
    return total;
}

uint32_t lnv_g2d_grid_query_point(const LnvG2dSpatialGrid *grid, LnvVec2 pt, uint32_t layer_mask,
                                  uint64_t *out_ids, uint32_t max_ids)
{
    int32_t cx, cy;
    uint32_t mask, ni, total = 0u;
    if (grid == NULL || grid->body_live == 0u || !g2d_vec2_finite_(pt)) return 0u;

    cx = g2d_cell_coord_(pt.x, grid->inv_cell_size);
    cy = g2d_cell_coord_(pt.y, grid->inv_cell_size);
    mask = grid->bucket_count - 1u;
    ni = grid->buckets[g2d_cell_hash_(cx, cy, mask)];
    /* A single cell contains each body at most once, so no dedup set is needed. */
    while (ni != G2D_GRID_NONE_) {
        const GridCellNode_ *nd = &grid->nodes[ni];
        if (nd->cx == cx && nd->cy == cy) {
            const GridBody_ *b = &grid->bodies[nd->body_idx];
            if (b->active &&
                (layer_mask == 0u || (b->layer_mask & layer_mask) != 0u) &&
                g2d_rect_has_pt_(b->aabb, pt)) {
                if (out_ids != NULL && total < max_ids) out_ids[total] = b->body_id;
                ++total;
            }
        }
        ni = nd->next;
    }
    return total;
}

uint32_t lnv_g2d_grid_query_ray(const LnvG2dSpatialGrid *grid, LnvVec2 origin, LnvVec2 dir,
                                float max_dist, uint32_t layer_mask,
                                uint64_t *out_ids, uint32_t max_ids)
{
    GridSeenSet_ seen;
    float dlen, t_max_x, t_max_y, t_delta_x, t_delta_y, t_cur = 0.0f;
    LnvVec2 d, end_pt;
    int32_t cx, cy, end_cx, end_cy, step_x, step_y;
    uint32_t mask, total = 0u, steps = 0u, i;

    if (grid == NULL || grid->body_live == 0u || !g2d_vec2_finite_(origin) ||
        !g2d_vec2_finite_(dir) || max_dist < 0.0f) {
        return 0u;
    }
    dlen = lnv_vec2_length(dir);
    if (dlen < 1e-6f) return 0u;
    d = lnv_vec2(dir.x / dlen, dir.y / dlen);
    end_pt = lnv_vec2_add(origin, lnv_vec2_scale(d, max_dist));

    cx = g2d_cell_coord_(origin.x, grid->inv_cell_size);
    cy = g2d_cell_coord_(origin.y, grid->inv_cell_size);
    end_cx = g2d_cell_coord_(end_pt.x, grid->inv_cell_size);
    end_cy = g2d_cell_coord_(end_pt.y, grid->inv_cell_size);

    step_x = d.x > 0.0f ? 1 : (d.x < 0.0f ? -1 : 0);
    step_y = d.y > 0.0f ? 1 : (d.y < 0.0f ? -1 : 0);

    if (step_x > 0) {
        t_max_x = ((float)(cx + 1) * grid->cell_size - origin.x) / d.x;
        t_delta_x = grid->cell_size / d.x;
    } else if (step_x < 0) {
        t_max_x = ((float)cx * grid->cell_size - origin.x) / d.x;
        t_delta_x = -grid->cell_size / d.x;
    } else {
        t_max_x = FLT_MAX;
        t_delta_x = FLT_MAX;
    }

    if (step_y > 0) {
        t_max_y = ((float)(cy + 1) * grid->cell_size - origin.y) / d.y;
        t_delta_y = grid->cell_size / d.y;
    } else if (step_y < 0) {
        t_max_y = ((float)cy * grid->cell_size - origin.y) / d.y;
        t_delta_y = -grid->cell_size / d.y;
    } else {
        t_max_y = FLT_MAX;
        t_delta_y = FLT_MAX;
    }

    memset(&seen, 0, sizeof(seen));
    mask = grid->bucket_count - 1u;

    for (;;) {
        uint32_t ni = grid->buckets[g2d_cell_hash_(cx, cy, mask)];
        while (ni != G2D_GRID_NONE_) {
            const GridCellNode_ *nd = &grid->nodes[ni];
            if (nd->cx == cx && nd->cy == cy) {
                const GridBody_ *b = &grid->bodies[nd->body_idx];
                if (b->active &&
                    (layer_mask == 0u || (b->layer_mask & layer_mask) != 0u) &&
                    g2d_ray_vs_rect_(b->aabb, origin, d, max_dist, NULL, NULL)) {
                    if (g2d_seen_insert_(&seen, nd->body_idx)) {
                        if (out_ids != NULL && total < max_ids) out_ids[total] = b->body_id;
                        ++total;
                    } else if (seen.overflowed) {
                        goto fallback_ray;
                    }
                }
            }
            ni = nd->next;
        }

        if (cx == end_cx && cy == end_cy) break;
        if (++steps > 65536u) goto fallback_ray;

        if (t_max_x < t_max_y) {
            t_cur = t_max_x;
            t_max_x += t_delta_x;
            cx += step_x;
        } else {
            t_cur = t_max_y;
            t_max_y += t_delta_y;
            cy += step_y;
        }
        if (t_cur > max_dist + grid->cell_size * 1e-3f) break;
    }
    return total;

fallback_ray:
    total = 0u;
    for (i = 0u; i < grid->body_count; ++i) {
        const GridBody_ *b = &grid->bodies[i];
        if (!b->active) continue;
        if (layer_mask != 0u && (b->layer_mask & layer_mask) == 0u) continue;
        if (!g2d_ray_vs_rect_(b->aabb, origin, d, max_dist, NULL, NULL)) continue;
        if (out_ids != NULL && total < max_ids) out_ids[total] = b->body_id;
        ++total;
    }
    return total;
}
