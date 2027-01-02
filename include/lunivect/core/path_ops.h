/*
 * Lunivect Core - 2D vector path operations, measurement, interpolation, and parametric shapes
 * (T6-FX-02, RFC-0029 §2.3).
 * SPDX-License-Identifier: MIT
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_PATH_OPS_H
#define LUNIVECT_CORE_PATH_OPS_H

#include "lunivect/core/alloc.h"
/* Reuses LnvPathVerb, LnvPathData, lnv_path_validate, LnvFillRule, LnvStrokeAlign, LnvStrokeCap,
 * and LnvStrokeJoin from core/path.h. Keep comment off the #include line for amalgamation. */
#include "lunivect/core/path.h"

LNV_EXTERN_C_BEGIN

#define LNV_PATH_OPS_MAX_VERBS          65536u
#define LNV_PATH_OPS_MAX_POINTS         262144u
#define LNV_PATH_OPS_MAX_OUTPUT_POINTS  524288u /* limits output point_count */
#define LNV_PATH_OPS_MAX_DASHES         64u     /* shared with Render2D §5.2 LnvCanvasStroke */
#define LNV_PATH_OPS_MAX_POLY_SIDES     1024u
#define LNV_PATH_OPS_COORD_LIMIT        1048576.0f /* |x|, |y| <= 2^20; quantized at 1/1024 */
#define LNV_PATH_OPS_DEFAULT_TOLERANCE  0.25f

/** Boolean set operation on two closed vector paths. @stability experimental */
typedef uint32_t LnvPathBoolOp;
#define LNV_PATH_BOOL_UNION     0u
#define LNV_PATH_BOOL_DIFF      1u /* a \ b */
#define LNV_PATH_BOOL_INTERSECT 2u
#define LNV_PATH_BOOL_XOR       3u

/**
 * Owned vector path output allocated with `alloc`; release with `lnv_path_owned_free`.
 * On entry to any path_ops function producing `*out_path`, it MUST either be empty
 * (`lnv_path_owned_default()` / zeroed) or have been produced earlier by this module using the
 * same `alloc` (existing capacity is reused without allocating when large enough).
 * Passing `out_path->alloc != NULL && out_path->alloc != alloc` returns LNV_ERR_INVALID_ARGUMENT.
 * On failure (after allocator verification), existing buffers are freed and `*out_path` is reset to empty.
 * @stability experimental
 */
typedef struct LnvPathOwned {
    uint32_t size;                /* = sizeof(LnvPathOwned) */
    const LnvAllocator *alloc;    /* borrowed; must outlive this value */
    LnvPathVerb *verbs;
    uint32_t verb_count;
    uint32_t verb_cap;            /* read-only for callers; do NOT modify */
    LnvVec2 *points;
    uint32_t point_count;
    uint32_t point_cap;           /* read-only for callers; do NOT modify */
    LnvFillRule fill_rule;
} LnvPathOwned;

/** Stroke expansion parameters for `lnv_path_stroke_to_outline`. @stability experimental */
typedef struct LnvPathStrokeDesc {
    uint32_t size;                /* = sizeof(LnvPathStrokeDesc) */
    float width;                  /* > 0, finite */
    LnvStrokeAlign align;
    LnvStrokeCap cap;
    LnvStrokeJoin join;
    float miter_limit;            /* 0 -> default 4.0f; finite >= 0 */
    const float *dashes;          /* optional; borrowed for call */
    uint32_t dash_count;          /* <= LNV_PATH_OPS_MAX_DASHES */
    float dash_offset;            /* finite */
    float tolerance;              /* path units; 0 -> 0.25f; negative or non-finite -> INVALID_ARGUMENT */
} LnvPathStrokeDesc;

/** Arc-length sample returned by `lnv_path_measure_sample`. @stability experimental */
typedef struct LnvPathSample {
    LnvVec2 position;
    LnvVec2 tangent;              /* unit tangent; (1,0) for degenerate zero-length path */
} LnvPathSample;

/** Regular N-gon parameters for `lnv_path_make_polygon`. @stability experimental */
typedef struct LnvPathPolygonDesc {
    uint32_t size;                /* = sizeof(LnvPathPolygonDesc) */
    LnvVec2 center;               /* finite */
    float radius;                 /* > 0, finite */
    uint32_t sides;               /* 3..LNV_PATH_OPS_MAX_POLY_SIDES */
    float rotation_rad;           /* finite; y-down, 0 = +x, increasing clockwise on screen */
    float corner_radius;          /* >= 0, finite; clamped to max supported by adjacent edges */
} LnvPathPolygonDesc;

/** Star polygon parameters for `lnv_path_make_star`. @stability experimental */
typedef struct LnvPathStarDesc {
    uint32_t size;                /* = sizeof(LnvPathStarDesc) */
    LnvVec2 center;               /* finite */
    float outer_radius;           /* > 0, finite */
    float inner_radius;           /* >= 0 and <= outer_radius, finite */
    uint32_t points;              /* 3..LNV_PATH_OPS_MAX_POLY_SIDES */
    float rotation_rad;           /* finite; y-down, first outer vertex at rotation_rad */
    float corner_radius;          /* >= 0, finite; clamped to max supported by adjacent edges */
} LnvPathStarDesc;

/** Arc / sector / annulus parameters for `lnv_path_make_arc`. @stability experimental */
typedef struct LnvPathArcDesc {
    uint32_t size;                /* = sizeof(LnvPathArcDesc) */
    LnvVec2 center;               /* finite */
    float radius;                 /* > 0, finite */
    float inner_radius;           /* >= 0 and < radius, finite; must be 0 when !closed_sector */
    float start_angle_rad;        /* finite; y-down, 0 = +x, increasing clockwise */
    float sweep_angle_rad;        /* finite; clamped to [-2*pi, 2*pi] */
    bool closed_sector;           /* true = pie/donut wedge (or full circle/annulus at +/-2*pi);
                                   * false = single open arc (inner_radius must be 0) */
} LnvPathArcDesc;

/** Opaque reusable path measurement cache; immutable after creation. @stability experimental */
typedef struct LnvPathMeasure LnvPathMeasure;

/** Return an empty LnvPathOwned. @stability experimental */
LNV_INLINE LnvPathOwned lnv_path_owned_default(void)
{
    LnvPathOwned o;
    o.size = (uint32_t)sizeof(LnvPathOwned);
    o.alloc = NULL;
    o.verbs = NULL;
    o.verb_count = 0u;
    o.verb_cap = 0u;
    o.points = NULL;
    o.point_count = 0u;
    o.point_cap = 0u;
    o.fill_rule = LNV_FILL_NONZERO;
    return o;
}

/** Return default-initialized LnvPathStrokeDesc. @stability experimental */
LNV_INLINE LnvPathStrokeDesc lnv_path_stroke_desc_default(void)
{
    LnvPathStrokeDesc d;
    d.size = (uint32_t)sizeof(LnvPathStrokeDesc);
    d.width = 1.0f;
    d.align = LNV_STROKE_CENTER;
    d.cap = LNV_STROKE_CAP_BUTT;
    d.join = LNV_STROKE_JOIN_MITER;
    d.miter_limit = 4.0f;
    d.dashes = NULL;
    d.dash_count = 0u;
    d.dash_offset = 0.0f;
    d.tolerance = LNV_PATH_OPS_DEFAULT_TOLERANCE;
    return d;
}

/** Return default-initialized LnvPathPolygonDesc. @stability experimental */
LNV_INLINE LnvPathPolygonDesc lnv_path_polygon_desc_default(void)
{
    LnvPathPolygonDesc d;
    d.size = (uint32_t)sizeof(LnvPathPolygonDesc);
    d.center.x = 0.0f;
    d.center.y = 0.0f;
    d.radius = 1.0f;
    d.sides = 6u;
    d.rotation_rad = 0.0f;
    d.corner_radius = 0.0f;
    return d;
}

/** Return default-initialized LnvPathStarDesc. @stability experimental */
LNV_INLINE LnvPathStarDesc lnv_path_star_desc_default(void)
{
    LnvPathStarDesc d;
    d.size = (uint32_t)sizeof(LnvPathStarDesc);
    d.center.x = 0.0f;
    d.center.y = 0.0f;
    d.outer_radius = 1.0f;
    d.inner_radius = 0.5f;
    d.points = 5u;
    d.rotation_rad = 0.0f;
    d.corner_radius = 0.0f;
    return d;
}

/** Return default-initialized LnvPathArcDesc. @stability experimental */
LNV_INLINE LnvPathArcDesc lnv_path_arc_desc_default(void)
{
    LnvPathArcDesc d;
    d.size = (uint32_t)sizeof(LnvPathArcDesc);
    d.center.x = 0.0f;
    d.center.y = 0.0f;
    d.radius = 1.0f;
    d.inner_radius = 0.0f;
    d.start_angle_rad = 0.0f;
    d.sweep_angle_rad = 0.0f;
    d.closed_sector = false;
    return d;
}

/** Return a non-owning LnvPathData view over `owned` (valid until mutated or freed).
 * @thread any-thread @ownership Borrows `owned`. @return LnvPathData value. @stability experimental */
LNV_INLINE LnvPathData lnv_path_owned_data(const LnvPathOwned *owned)
{
    LnvPathData d;
    if (owned == NULL) {
        d.verbs = NULL;
        d.verb_count = 0u;
        d.points = NULL;
        d.point_count = 0u;
        return d;
    }
    d.verbs = owned->verbs;
    d.verb_count = owned->verb_count;
    d.points = owned->points;
    d.point_count = owned->point_count;
    return d;
}

/** Release arrays inside `owned` and reset fields to empty. Safe on zeroed/empty structs.
 * @thread any-thread @ownership Releases buffers allocated with `owned->alloc`. @return None.
 * @stability experimental */
LNV_API void lnv_path_owned_free(LnvPathOwned *owned);

/**
 * Boolean op (UNION / DIFF / INTERSECT / XOR) using self-authored fixed-point winding
 * arrangement (`|coord| <= 2^20`, step `1/1024`) on segments flattened within `tolerance` (path
 * units; 0 -> 0.25f; negative or non-finite -> LNV_ERR_INVALID_ARGUMENT).
 * Output contains MOVE/LINE/CLOSE only, non-self-intersecting in fixed-point grid space
 * (1/1024 step; note that for `|coord| >= 2^14`, single-precision float ulp exceeds 1/1024),
 * with fixed y-down winding (outer CW / positive signed area, holes CCW / negative signed area)
 * and fill_rule = LNV_FILL_NONZERO (identical coverage under LNV_FILL_EVEN_ODD).
 * `LNV_ERR_LIMIT_EXCEEDED` is also returned if snap-rounding does not converge or chaining detects
 * an unclosed ring (no geometry is silently dropped).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_boolean(const LnvAllocator *alloc,
                                                  const LnvPathData *a,
                                                  LnvFillRule a_rule,
                                                  const LnvPathData *b,
                                                  LnvFillRule b_rule,
                                                  LnvPathBoolOp op,
                                                  float tolerance,
                                                  LnvPathOwned *out_path);

/**
 * Isotropic inward/outward path offset (`distance > 0` expands, `< 0` shrinks).
 * It moves the edge of an area: contours without one (a point, a single line) are left out. For a band around a line
 * use `lnv_path_stroke_to_outline`.
 * Output geometry, fixed-point range, winding, and `fill_rule` match `lnv_path_boolean`.
 * With `LNV_STROKE_JOIN_ROUND`, the effective input budget is roughly ~50k segments due to arc expansion.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_offset(const LnvAllocator *alloc,
                                                 const LnvPathData *path,
                                                 LnvFillRule fill_rule,
                                                 float distance,
                                                 LnvStrokeJoin join,
                                                 float miter_limit,
                                                 float tolerance,
                                                 LnvPathOwned *out_path);

/**
 * Convert a stroked path (align/cap/join/dash) into a filled outline path.
 * Open contours (contours without CLOSE whose endpoints do not coincide) are always stroked as
 * `LNV_STROKE_CENTER` regardless of `desc->align`.
 * Output geometry, fixed-point range, winding, and `fill_rule` match `lnv_path_boolean`.
 * With `LNV_STROKE_JOIN_ROUND`, the effective input budget is roughly ~50k segments due to arc expansion.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_stroke_to_outline(const LnvAllocator *alloc,
                                                            const LnvPathData *path,
                                                            const LnvPathStrokeDesc *desc,
                                                            LnvPathOwned *out_path);

/**
 * Simplify per contour via Ramer-Douglas-Peucker (`epsilon >= 0`, finite).
 * Input curves are flattened at tolerance `epsilon / 4` (or `0.25f` when `epsilon == 0`); output
 * is a polyline (MOVE/LINE/CLOSE) keeping closed contours closed. `epsilon == 0` removes only
 * duplicate and collinear vertices, up to the rounding of float coordinates: no point of the
 * outline moves by more than about two units in the last place of its coordinates.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_simplify(const LnvAllocator *alloc,
                                                   const LnvPathData *path,
                                                   float epsilon,
                                                   LnvPathOwned *out_path);

/**
 * Copy `path`, flatten it once within `tolerance` (0 -> 0.25f; negative/non-finite -> INVALID_ARGUMENT),
 * and cache cumulative arc lengths (plus original curve segments for exact de Casteljau splitting).
 * `*out_measure = NULL` on failure.
 * @thread any-thread (immutable after creation; concurrent reads across threads are safe).
 * @ownership Caller owns `*out_measure`; free with `lnv_path_measure_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_measure_create(const LnvAllocator *alloc,
                                                         const LnvPathData *path,
                                                         float tolerance,
                                                         LnvPathMeasure **out_measure);

/** Destroy `measure` (NULL is a no-op).
 * @thread any-thread (after all concurrent reads stop). @ownership Consumes `measure`. @return None.
 * @stability experimental */
LNV_API void lnv_path_measure_destroy(LnvPathMeasure *measure);

/** Return total arc length over all contours (0.0f for NULL or empty measure).
 * @thread any-thread (immutable). @ownership Borrows `measure`. @return Total arc length.
 * @stability experimental */
LNV_API float lnv_path_measure_length(const LnvPathMeasure *measure);

/**
 * Sample position and unit tangent at arc-length `distance` in O(log n).
 * Finite `distance` is clamped to `[0, length]`; non-finite `distance` returns LNV_ERR_INVALID_ARGUMENT.
 * @thread any-thread (immutable). @ownership Borrows `measure`, writes `*out_sample`.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_path_measure_sample(const LnvPathMeasure *measure,
                                          float distance,
                                          LnvPathSample *out_sample);

/**
 * Extract sub-path over `[start_distance, end_distance]` by splitting the ORIGINAL curves
 * (de Casteljau), NOT the flattened polyline. Non-finite distances return LNV_ERR_INVALID_ARGUMENT;
 * finite `start_distance >= end_distance` yields an empty result (or no-op when `append == true`).
 * When a segment spans multiple contours, each contour starts with MOVE_TO; output contains no
 * CLOSE verbs (a closed contour's closing edge is emitted as LINE_TO).
 * Regardless of `append`, `out_path->alloc` MUST be NULL or equal to `measure`'s allocator;
 * otherwise returns LNV_ERR_INVALID_ARGUMENT.
 * @thread any-thread (immutable). @ownership Caller owns `*out_path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_measure_segment(const LnvPathMeasure *measure,
                                                          float start_distance,
                                                          float end_distance,
                                                          bool append,
                                                          LnvPathOwned *out_path);

/**
 * Linearly interpolate (or extrapolate) two paths with identical verb topology.
 * Accepts ANY finite `t` (supports overshoot springs/back-easing); non-finite `t` or mismatched
 * verb sequence returns LNV_ERR_INVALID_ARGUMENT (and resets `*out_path` to empty per contract).
 * Aliasing `a` or `b` with `out_path` (when existing capacity suffices) is safe via `memmove`.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_interpolate(const LnvAllocator *alloc,
                                                      const LnvPathData *a,
                                                      const LnvPathData *b,
                                                      float t,
                                                      LnvPathOwned *out_path);

/** Construct regular N-gon path (y-down, first vertex at `rotation_rad`; `corner_radius` clamped).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_make_polygon(const LnvAllocator *alloc,
                                                       const LnvPathPolygonDesc *desc,
                                                       LnvPathOwned *out_path);

/** Construct star polygon path (y-down, first outer vertex at `rotation_rad`; `corner_radius` clamped).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_make_star(const LnvAllocator *alloc,
                                                    const LnvPathStarDesc *desc,
                                                    LnvPathOwned *out_path);

/**
 * Construct open arc, pie sector, or annular donut sector (cubic Bezier arcs <= 90 deg).
 * `inner_radius >= radius` or (`!closed_sector && inner_radius > 0`) returns LNV_ERR_INVALID_ARGUMENT.
 * Closed sector with `|sweep_angle_rad| >= 2*pi` produces a full circle or annulus (opposite winding).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_path_make_arc(const LnvAllocator *alloc,
                                                   const LnvPathArcDesc *desc,
                                                   LnvPathOwned *out_path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_PATH_OPS_H */
