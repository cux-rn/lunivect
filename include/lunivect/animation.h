/*
 * Lunivect Animation - Easing curves, analytical damped springs, keyframe tracks, and a
 * multi-clock property animation driver (T2-ANIM-01, RFC-0010).
 * SPDX-License-Identifier: MIT
 *
 * Depends strictly on Lunivect::Core. Does NOT read any OS/audio/GPU clock internally; callers
 * supply explicit sample timestamps and discontinuity generations per clock slot.
 */
#ifndef LUNIVECT_ANIMATION_H
#define LUNIVECT_ANIMATION_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

/* ==== Handles & Objects ================================================== */

/** Generational handle type tag reserved for Animation (07-memory-and-lifetime.md §1: 0x70-0x7F). */
#define LNV_HANDLE_TAG_ANIM 0x71u

typedef struct LnvAnimDriver LnvAnimDriver;
typedef struct LnvAnim {
    uint64_t id;
} LnvAnim;

LNV_INLINE bool lnv_anim_is_valid(LnvAnim a) { return a.id != 0u; }

/* ==== Easing Curves ====================================================== */

typedef uint32_t LnvEaseKind;
#define LNV_EASE_LINEAR       0u  /* f(t) = t */
#define LNV_EASE_EASE         1u  /* CSS ease:        cubic-bezier(0.25, 0.10, 0.25, 1.00) */
#define LNV_EASE_EASE_IN      2u  /* CSS ease-in:     cubic-bezier(0.42, 0.00, 1.00, 1.00) */
#define LNV_EASE_EASE_OUT     3u  /* CSS ease-out:    cubic-bezier(0.00, 0.00, 0.58, 1.00) */
#define LNV_EASE_EASE_IN_OUT  4u  /* CSS ease-in-out: cubic-bezier(0.42, 0.00, 0.58, 1.00) */
#define LNV_EASE_STANDARD     5u  /* UI standard:     cubic-bezier(0.20, 0.00, 0.00, 1.00) */
#define LNV_EASE_EMPHASIZED   6u  /* UI emphasized:   cubic-bezier(0.05, 0.70, 0.10, 1.00) */
#define LNV_EASE_DECELERATE   7u  /* Enter / arrive:  cubic-bezier(0.00, 0.00, 0.20, 1.00) */
#define LNV_EASE_ACCELERATE   8u  /* Exit / dismiss:  cubic-bezier(0.30, 0.00, 1.00, 1.00) */
#define LNV_EASE_CUBIC_BEZIER 9u  /* Custom (x1, y1, x2, y2); x1, x2 must lie in [0, 1] */
#define LNV_EASE_STEPS       10u  /* CSS steps(count, step_pos); count >= 1 */

typedef uint32_t LnvStepPosition;
#define LNV_STEP_JUMP_END   0u  /* default; holds start value until first step */
#define LNV_STEP_JUMP_START 1u  /* jumps immediately at t > 0 */
#define LNV_STEP_JUMP_NONE  2u  /* requires step_count >= 2 */
#define LNV_STEP_JUMP_BOTH  3u

typedef struct LnvEasing {
    LnvEaseKind kind;
    float x1, y1, x2, y2;         /* used when kind == LNV_EASE_CUBIC_BEZIER */
    uint32_t step_count;          /* used when kind == LNV_EASE_STEPS (>= 1) */
    LnvStepPosition step_pos;     /* used when kind == LNV_EASE_STEPS */
} LnvEasing;

LNV_INLINE LnvEasing lnv_easing_preset(LnvEaseKind kind)
{
    LnvEasing e;
    e.kind = kind;
    e.x1 = 0.0f;
    e.y1 = 0.0f;
    e.x2 = 0.0f;
    e.y2 = 0.0f;
    e.step_count = 0u;
    e.step_pos = LNV_STEP_JUMP_END;
    return e;
}

LNV_INLINE LnvEasing lnv_easing_cubic_bezier(float x1, float y1, float x2, float y2)
{
    LnvEasing e;
    e.kind = LNV_EASE_CUBIC_BEZIER;
    e.x1 = x1;
    e.y1 = y1;
    e.x2 = x2;
    e.y2 = y2;
    e.step_count = 0u;
    e.step_pos = LNV_STEP_JUMP_END;
    return e;
}

LNV_INLINE LnvEasing lnv_easing_steps(uint32_t count, LnvStepPosition pos)
{
    LnvEasing e;
    e.kind = LNV_EASE_STEPS;
    e.x1 = 0.0f;
    e.y1 = 0.0f;
    e.x2 = 0.0f;
    e.y2 = 0.0f;
    e.step_count = count;
    e.step_pos = pos;
    return e;
}

/**
 * Validate an easing descriptor (known kind, finite control points, x1/x2 in [0,1], valid steps).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Does not retain `easing`.
 * @thread any-thread
 */
LNV_API LnvResult lnv_ease_validate(const LnvEasing *easing);

/**
 * Evaluate an easing curve at normalized time `t` (clamped to [0, 1]; NaN -> 0).
 * Output may overshoot [0, 1] for cubic-bezier curves with y1/y2 outside [0, 1].
 * Invalid `easing` asserts in Debug builds and falls back to linear in Release builds.
 * @return Evaluated easing output.
 * @ownership Does not retain `easing`.
 * @thread any-thread
 */
LNV_API float lnv_ease_eval(const LnvEasing *easing, float t);

/* ==== Analytical Damped Spring =========================================== */

typedef struct LnvSpringParams {
    float mass;          /* > 0; 0 -> default 1.0 */
    float stiffness;     /* > 0; 0 -> default 180.0 (N/m) */
    float damping;       /* > 0; 0 -> critical damping 2 * sqrt(stiffness * mass) */
    float rest_delta;    /* displacement threshold for settled; <= 0 -> default 1e-3f */
    float rest_velocity; /* velocity threshold (units/s) for settled; <= 0 -> default 1e-3f */
} LnvSpringParams;

typedef struct LnvSpringSample {
    float value;
    float velocity;      /* units per second */
    bool settled;        /* true when |value - target| <= rest_delta && |velocity| <= rest_velocity */
} LnvSpringSample;

/**
 * Build spring parameters from damping ratio `damping_ratio` (> 0; <1 underdamped, 1 critical,
 * >1 overdamped) and `stiffness` (> 0) with mass = 1.0.
 * @return Populated LnvSpringParams value.
 * @ownership Pure value return; no heap ownership.
 * @thread any-thread
 */
LNV_API LnvSpringParams lnv_spring_from_ratio(float damping_ratio, float stiffness);

/**
 * Validate spring parameters (finite values; mass/stiffness/damping >= 0; rest thresholds finite).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Does not retain `params`.
 * @thread any-thread
 */
LNV_API LnvResult lnv_spring_validate(const LnvSpringParams *params);

/**
 * Analytically evaluate a 1D damped spring at elapsed time `t_sec` (>= 0) starting from
 * `(from, velocity0)` toward `target`. Handles underdamped, critically damped, and overdamped
 * regimes in double precision. When `settled` is true, `out->value` snaps to `target` and
 * `out->velocity` snaps to 0.
 * @return Writes result into `*out` (no-op if `out == NULL`).
 * @ownership Does not retain `params` or `out`.
 * @thread any-thread
 */
LNV_API void lnv_spring_eval(const LnvSpringParams *params, float from, float target, float velocity0,
                             double t_sec, LnvSpringSample *out);

/* ==== Typed Values, 2D Transform & Color Interpolation =================== */

typedef uint32_t LnvAnimValueType;
#define LNV_ANIM_VALUE_FLOAT        0u
#define LNV_ANIM_VALUE_VEC2         1u
#define LNV_ANIM_VALUE_VEC3         2u
#define LNV_ANIM_VALUE_VEC4         3u
#define LNV_ANIM_VALUE_COLOR        4u  /* LnvColor (linear RGBA floats, straight alpha) */
#define LNV_ANIM_VALUE_TRANSFORM_2D 5u  /* decomposed LnvTransform2D */
#define LNV_ANIM_VALUE_DISCRETE_I32 6u  /* enum / bool / index; step interpolation only */

typedef uint32_t LnvAnimColorSpace;
#define LNV_ANIM_COLOR_OKLAB        0u  /* default; perceptual OKLab L/a/b + alpha (01-time-and-clocks §7.1) */
#define LNV_ANIM_COLOR_SRGB         1u  /* sRGB-encoded space, matching Render2D gradients (RFC-0007) & CSS */
#define LNV_ANIM_COLOR_LINEAR_SRGB  2u  /* linear sRGB RGBA */

/**
 * Decomposed 2D affine transform: T(translate) * R(rotation_rad) * SkewX(skew_x) * S(scale),
 * where `skew_x` is the horizontal shear factor ([[1, skew_x, 0], [0, 1, 0], [0, 0, 1]]).
 */
typedef struct LnvTransform2D {
    LnvVec2 translate;
    float rotation_rad;
    LnvVec2 scale;
    float skew_x;
} LnvTransform2D;

LNV_INLINE LnvTransform2D lnv_transform2d_identity(void)
{
    LnvTransform2D tr;
    tr.translate = lnv_vec2(0.0f, 0.0f);
    tr.rotation_rad = 0.0f;
    tr.scale = lnv_vec2(1.0f, 1.0f);
    tr.skew_x = 0.0f;
    return tr;
}

/**
 * Compose a decomposed 2D transform into Core's column-major LnvMat3.
 * @return Composed 3x3 affine matrix.
 * @ownership Pure value return; no heap ownership.
 * @thread any-thread
 */
LNV_API LnvMat3 lnv_transform2d_to_mat3(LnvTransform2D tr);

typedef struct LnvAnimValue {
    LnvAnimValueType type;
    union {
        float f32;
        LnvVec2 vec2;
        LnvVec3 vec3;
        LnvVec4 vec4;
        LnvColor color;
        LnvTransform2D transform2d;
        int32_t i32;
    } v;
} LnvAnimValue;

LNV_INLINE LnvAnimValue lnv_anim_value_f32(float x)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_FLOAT;
    a.v.f32 = x;
    return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_vec2(LnvVec2 v)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_VEC2;
    a.v.vec2 = v;
    return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_vec3(LnvVec3 v)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_VEC3;
    a.v.vec3 = v;
    return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_vec4(LnvVec4 v)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_VEC4;
    a.v.vec4 = v;
    return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_color(LnvColor linear_rgba)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_COLOR;
    a.v.color = linear_rgba;
    return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_color8(LnvColor8 srgb)
{
    return lnv_anim_value_color(lnv_color8_to_linear(srgb));
}
LNV_INLINE LnvAnimValue lnv_anim_value_transform2d(LnvTransform2D tr)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_TRANSFORM_2D;
    a.v.transform2d = tr;
    return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_i32(int32_t v)
{
    LnvAnimValue a;
    a.type = LNV_ANIM_VALUE_DISCRETE_I32;
    a.v.i32 = v;
    return a;
}

/**
 * Interpolate between two values of the same type at factor `t` (may be outside [0, 1] for
 * overshooting cubic-bezier or spring curves).
 * - COLOR: interpolated in `color_space` (OKLab, sRGB-encoded, or linear sRGB) using
 *   premultiplied-alpha coordinates in all three spaces; output is straight linear LnvColor.
 * - DISCRETE_I32: returns `a` for t < 0.5f and `b` for t >= 0.5f (t >= 1.0f always returns `b`).
 * - Type mismatch: asserts in Debug builds and returns `*a`.
 * @return Interpolated LnvAnimValue.
 * @ownership Does not retain `a` or `b`.
 * @thread any-thread
 */
LNV_API LnvAnimValue lnv_anim_value_lerp(const LnvAnimValue *a, const LnvAnimValue *b, float t,
                                         LnvAnimColorSpace color_space);

/* ==== Keyframe Tracks ==================================================== */

#define LNV_ANIM_MAX_KEYFRAMES 1024u

typedef struct LnvKeyframe {
    float time_norm;       /* normalized position in [0.0, 1.0]; monotonically non-decreasing */
    LnvAnimValue value;    /* all keyframes in a track must share the same value.type */
    LnvEasing easing;      /* easing applied to the segment [this keyframe -> next keyframe] */
} LnvKeyframe;

typedef struct LnvAnimTrack {
    const LnvKeyframe *keyframes; /* borrowed; must remain valid during validate/sample */
    uint32_t keyframe_count;      /* 2 .. LNV_ANIM_MAX_KEYFRAMES */
    LnvAnimColorSpace color_space;
} LnvAnimTrack;

/**
 * Validate a keyframe track (count in [2, LNV_ANIM_MAX_KEYFRAMES], timestamps finite in [0, 1]
 * starting at 0.0 and ending at 1.0, uniform valid value types with finite components, valid
 * segment easings and color space).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED (> LNV_ANIM_MAX_KEYFRAMES).
 * @ownership Does not retain `track` or `track->keyframes`.
 * @thread any-thread
 */
LNV_API LnvResult lnv_anim_track_validate(const LnvAnimTrack *track);

/**
 * Sample a validated track at normalized time `t_norm` (clamped to [0, 1]) via O(log N) binary
 * search with zero heap allocations. For duplicate timestamps, evaluates at the right-most
 * keyframe with time_norm <= t_norm.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Does not retain `track` or `out_value`.
 * @thread any-thread
 */
LNV_API LnvResult lnv_anim_track_sample(const LnvAnimTrack *track, float t_norm, LnvAnimValue *out_value);

/* ==== Multi-Clock Property Animation Driver ============================== */

typedef uint32_t LnvAnimClock;
#define LNV_ANIM_CLOCK_UI         0u  /* Display clock D (t_present in H ns) */
#define LNV_ANIM_CLOCK_CONTENT    1u  /* Audio/Media content clock C(t_present) in ns */
#define LNV_ANIM_CLOCK_SIMULATION 2u  /* Fixed-step game simulation clock S in ns */
#define LNV_ANIM_CLOCK_MANUAL     3u  /* Explicit manual/scrubbing clock in ns */
#define LNV_ANIM_CLOCK_COUNT      4u

typedef uint32_t LnvAnimState;
#define LNV_ANIM_STATE_IDLE      0u  /* Created with START_PAUSED, never stepped */
#define LNV_ANIM_STATE_DELAYED   1u  /* Waiting for delay_ns to elapse */
#define LNV_ANIM_STATE_RUNNING   2u  /* Actively advancing */
#define LNV_ANIM_STATE_PAUSED    3u  /* Frozen at current local time */
#define LNV_ANIM_STATE_FINISHED  4u  /* Reached end (or spring settled) */
#define LNV_ANIM_STATE_CANCELLED 5u  /* Cancelled explicitly via lnv_anim_cancel */
#define LNV_ANIM_STATE_INVALID   6u  /* Invalid or stale handle (returned by lnv_anim_state) */

typedef uint32_t LnvAnimDirection;
#define LNV_ANIM_DIR_NORMAL            0u
#define LNV_ANIM_DIR_REVERSE           1u
#define LNV_ANIM_DIR_ALTERNATE         2u
#define LNV_ANIM_DIR_ALTERNATE_REVERSE 3u

typedef uint32_t LnvAnimFillMode;
#define LNV_ANIM_FILL_NONE      0u  /* Outside active window, does not hold boundary value */
#define LNV_ANIM_FILL_FORWARDS  1u  /* Holds final value after FINISHED until destroyed */
#define LNV_ANIM_FILL_BACKWARDS 2u  /* Emits initial value during DELAYED */
#define LNV_ANIM_FILL_BOTH      3u

#define LNV_ANIM_REPEAT_INFINITE UINT32_MAX

/* Animation creation flags */
#define LNV_ANIM_ESSENTIAL       0x1u  /* Preserved under reduced motion (progress/spinner) */
#define LNV_ANIM_AUTO_DESTROY    0x2u  /* Recycle handle automatically after FINISHED/CANCELLED callback */
#define LNV_ANIM_START_PAUSED    0x4u  /* Start in IDLE until lnv_anim_play/resume */
#define LNV_ANIM_SPRING          0x8u  /* Use desc->spring analytical solver instead of duration/easing */
#define LNV_ANIM_ABSOLUTE_CLOCK 0x10u  /* Anchor at desc->start_time_ns on the bound clock (e.g. CONTENT) */

typedef struct LnvAnimCallbackInfo {
    LnvAnim anim;
    uint64_t target_id;   /* opaque to Animation (e.g. LnvNode.id in UI) */
    uint32_t prop_id;     /* opaque to Animation (e.g. LnvPropId in UI) */
    LnvAnimState state;
    LnvAnimValue value;   /* current sampled value (valid on update & finish) */
} LnvAnimCallbackInfo;

typedef void (*LnvAnimCallbackFn)(const LnvAnimCallbackInfo *info, void *user);

typedef struct LnvAnimDriverDesc {
    uint32_t size;             /* = sizeof(LnvAnimDriverDesc) */
    uint32_t initial_capacity; /* pre-allocated handle slots; 0 = 64 */
    uint32_t flags;            /* reserved; must be 0 */
} LnvAnimDriverDesc;

/**
 * Create an animation driver belonging to `ctx`'s owner thread.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_driver`; destroy with lnv_anim_driver_destroy before lnv_context_destroy.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_driver_create(LnvContext *ctx, const LnvAnimDriverDesc *desc,
                                         LnvAnimDriver **out_driver);

/**
 * Destroy driver and all remaining animations without invoking callbacks. Accepts NULL.
 * Must NOT be called from inside a driver callback (logs error in Release, asserts in Debug).
 * @return None.
 * @ownership Releases `driver` and all owned animation state.
 * @thread owner-thread
 */
LNV_API void lnv_anim_driver_destroy(LnvAnimDriver *driver);

/**
 * Toggle system "reduced motion" preference (01-time-and-clocks.md §7.4).
 * When true, non-essential animations (without LNV_ANIM_ESSENTIAL) treat effective delay and
 * duration as 0 and complete on the next step, still delivering their final value and FINISHED callback.
 * @return None.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API void lnv_anim_driver_set_reduced_motion(LnvAnimDriver *driver, bool reduced);

/**
 * Query the current reduced-motion setting of `driver` (false if `driver == NULL`).
 * @return true if reduced motion is enabled.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API bool lnv_anim_driver_reduced_motion(const LnvAnimDriver *driver);

typedef struct LnvAnimDesc {
    uint32_t size;                  /* = sizeof(LnvAnimDesc) */
    LnvAnimClock clock;             /* default LNV_ANIM_CLOCK_UI (0) */
    uint32_t flags;                 /* LNV_ANIM_* */

    /* Value source: either (keyframes != NULL && keyframe_count >= 2) OR (from -> to).
     * When LNV_ANIM_SPRING is set, uses `from`, `to`, `initial_velocity`, and `spring` (keyframes must be NULL). */
    LnvAnimValue from;
    LnvAnimValue to;
    const LnvKeyframe *keyframes;   /* copied into driver on create; caller may free immediately */
    uint32_t keyframe_count;
    LnvAnimColorSpace color_space;

    /* Timing (for non-spring animations) */
    int64_t delay_ns;               /* >= 0 */
    int64_t duration_ns;            /* >= 0; 0 snaps immediately to end on first active step */
    int64_t start_time_ns;          /* used only when LNV_ANIM_ABSOLUTE_CLOCK is set */
    LnvEasing easing;               /* used for from->to (ignored when keyframes or spring are used) */
    uint32_t repeat_count;          /* 0 = play once; N = N+1 total iterations; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;                    /* 0.0f -> default 1.0f; must be > 0 */

    /* Analytical spring (used when LNV_ANIM_SPRING is set) */
    LnvSpringParams spring;
    float initial_velocity[6];      /* scalar/vec/color/transform component initial velocities (units/s) */

    /* Decoupled delivery */
    uint64_t target_id;             /* opaque caller tag (e.g. LnvNode.id) */
    uint32_t prop_id;               /* opaque caller tag (e.g. LnvPropId) */
    LnvAnimCallbackFn on_update;    /* called when sampled value changes (or on first active step) */
    LnvAnimCallbackFn on_complete;  /* called once on transition to FINISHED */
    LnvAnimCallbackFn on_cancel;    /* called once on transition to CANCELLED */
    void *user;                     /* borrowed until anim is destroyed/cancelled/auto-destroyed */
} LnvAnimDesc;

/**
 * Create an animation in `driver`. Starts immediately (RUNNING or DELAYED) unless
 * LNV_ANIM_START_PAUSED is set. Safe to call from inside a driver callback.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_anim` unless LNV_ANIM_AUTO_DESTROY is set; destroy with lnv_anim_destroy.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_create(LnvAnimDriver *driver, const LnvAnimDesc *desc, LnvAnim *out_anim);

/**
 * Destroy an animation handle immediately without firing on_cancel. Accepts invalid/stale handles.
 * Safe to call from inside a driver callback (slot reclamation is deferred until step returns).
 * @return None.
 * @ownership Releases the animation slot in `driver`.
 * @thread owner-thread
 */
LNV_API void lnv_anim_destroy(LnvAnimDriver *driver, LnvAnim anim);

/**
 * Start or restart an animation from local time 0.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_play(LnvAnimDriver *driver, LnvAnim anim);

/**
 * Pause a RUNNING or DELAYED animation, preserving local progress and spring velocity.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_pause(LnvAnimDriver *driver, LnvAnim anim);

/**
 * Resume a PAUSED or IDLE animation seamlessly from the current clock time.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_resume(LnvAnimDriver *driver, LnvAnim anim);

/**
 * Cancel an animation: transitions to CANCELLED, synchronously invokes `on_cancel`, and recycles
 * the handle if LNV_ANIM_AUTO_DESTROY is set.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`; recycles `anim` when LNV_ANIM_AUTO_DESTROY is set.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_cancel(LnvAnimDriver *driver, LnvAnim anim);

/**
 * Jump an animation to its final value, synchronously invoking `on_update` and `on_complete`,
 * transitioning to FINISHED (and recycling the handle if LNV_ANIM_AUTO_DESTROY is set).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`; recycles `anim` when LNV_ANIM_AUTO_DESTROY is set.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_finish(LnvAnimDriver *driver, LnvAnim anim);

/**
 * Seek local elapsed time (in ns, >= 0); updates sampled value and synchronously invokes `on_update`.
 * Animations created with LNV_ANIM_ABSOLUTE_CLOCK return LNV_ERR_UNSUPPORTED (scrub them via clock
 * `generation` discontinuities in lnv_anim_driver_step_clock instead).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_UNSUPPORTED, or
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_seek(LnvAnimDriver *driver, LnvAnim anim, int64_t local_time_ns);

/**
 * Change playback speed multiplier (> 0) without a discontinuous jump in the current value.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_set_speed(LnvAnimDriver *driver, LnvAnim anim, float speed);

/**
 * Retarget a from->to or spring animation to `new_to` (same value type):
 * - Spring: preserves exact instantaneous `(value, velocity)` and resets t = 0 toward `new_to`.
 * - Timed from->to: sets `from = current_value`, `to = new_to`, resets local time to 0; updates
 *   duration if `new_duration_ns > 0`, otherwise keeps existing duration.
 * Keyframe-track animations return LNV_ERR_UNSUPPORTED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
 * @ownership Does not retain `new_to`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_retarget(LnvAnimDriver *driver, LnvAnim anim, const LnvAnimValue *new_to,
                                    int64_t new_duration_ns);

/**
 * Query current animation state (returns LNV_ANIM_STATE_INVALID for invalid or stale handles).
 * @return LnvAnimState value.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvAnimState lnv_anim_state(const LnvAnimDriver *driver, LnvAnim anim);

/**
 * Read the current sampled value of `anim`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Does not retain `out_value`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_get_value(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value);

/**
 * Normalized progress in [0, 1] of the current iteration (0.0f for invalid or stale handles).
 * @return Progress in [0, 1].
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API float lnv_anim_progress(const LnvAnimDriver *driver, LnvAnim anim);

/**
 * Advance all animations bound to `clock` to `time_ns` (with clock discontinuity `generation`).
 * Zero heap allocations in steady state. Calling reentrantly from inside a callback on the same
 * driver returns LNV_ERR_PRECONDITION and asserts in Debug builds.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_driver_step_clock(LnvAnimDriver *driver, LnvAnimClock clock, int64_t time_ns,
                                             uint32_t generation);

/**
 * Convenience wrapper: lnv_anim_driver_step_clock(driver, LNV_ANIM_CLOCK_UI, ui_time_ns, 0u).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_driver_step(LnvAnimDriver *driver, int64_t ui_time_ns);

/**
 * Return true iff at least one animation bound to `clock` is RUNNING (DELAYED does NOT count as
 * active; invalid `clock` returns false).
 * @return true if `clock` has at least one RUNNING animation.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API bool lnv_anim_driver_is_active(const LnvAnimDriver *driver, LnvAnimClock clock);

/**
 * Return the earliest future `time_ns` on `clock` when a DELAYED animation will become RUNNING
 * (or INT64_MAX if none; if a RUNNING animation exists on `clock`, returns that clock's last_time_ns).
 * Calling on the wrong thread logs an error (asserts in Debug) and returns 0 so callers wake
 * immediately rather than stalling on INT64_MAX.
 * @return Deadline timestamp in ns, INT64_MAX if idle, or 0 on wrong thread.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API int64_t lnv_anim_driver_next_deadline_ns(const LnvAnimDriver *driver, LnvAnimClock clock);

/**
 * Return the number of live animation handles in `driver` (0 if `driver == NULL`).
 * @return Live handle count.
 * @ownership Borrows `driver`.
 * @thread owner-thread
 */
LNV_API uint32_t lnv_anim_driver_count(const LnvAnimDriver *driver);

LNV_EXTERN_C_END

#endif /* LUNIVECT_ANIMATION_H */
