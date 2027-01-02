# Module `animation`

Generated from the headers below; do not edit.

## `lunivect/animation.h`

Lunivect Animation - Easing curves, analytical damped springs, keyframe tracks, and a
multi-clock property animation driver (T2-ANIM-01, RFC-0010).
SPDX-License-Identifier: MIT

Depends strictly on Lunivect::Core. Does NOT read any OS/audio/GPU clock internally; callers
supply explicit sample timestamps and discontinuity generations per clock slot.

@stability stable (RFC-0010 core; Storyboard & Timeline section below is @stability experimental)

### Handles & Objects

```c
#define LNV_HANDLE_TAG_ANIM 0x71u
```

Generational handle type tag reserved for Animation (07-memory-and-lifetime.md §1: 0x70-0x7F).

#### `LnvAnimDriver`

```c
typedef struct LnvAnimDriver LnvAnimDriver;
```

#### `LnvAnim`

```c
typedef struct LnvAnim {
    uint64_t id;
} LnvAnim;
```

#### `lnv_anim_is_null`

```c
LNV_INLINE bool lnv_anim_is_null(LnvAnim a);
```

### Easing Curves

#### `LnvEaseKind`

```c
typedef uint32_t LnvEaseKind;
```

```c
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
```

#### `LnvStepPosition`

```c
typedef uint32_t LnvStepPosition;
```

```c
#define LNV_STEP_JUMP_END   0u  /* default; holds start value until first step */
#define LNV_STEP_JUMP_START 1u  /* jumps immediately at t > 0 */
#define LNV_STEP_JUMP_NONE  2u  /* requires step_count >= 2 */
#define LNV_STEP_JUMP_BOTH  3u
```

#### `LnvEasing`

```c
typedef struct LnvEasing {
    LnvEaseKind kind;
    float x1, y1, x2, y2;         /* used when kind == LNV_EASE_CUBIC_BEZIER */
    uint32_t step_count;          /* used when kind == LNV_EASE_STEPS (>= 1) */
    LnvStepPosition step_pos;     /* used when kind == LNV_EASE_STEPS */
} LnvEasing;
```

#### `lnv_easing_preset`

```c
LNV_INLINE LnvEasing lnv_easing_preset(LnvEaseKind kind)
;
```

#### `lnv_easing_cubic_bezier`

```c
LNV_INLINE LnvEasing lnv_easing_cubic_bezier(float x1, float y1, float x2, float y2)
;
```

#### `lnv_easing_steps`

```c
LNV_INLINE LnvEasing lnv_easing_steps(uint32_t count, LnvStepPosition pos)
;
```

#### `lnv_ease_validate`

```c
LNV_API LnvResult lnv_ease_validate(const LnvEasing *easing);
```

Validate an easing descriptor (known kind, finite control points, x1/x2 in [0,1], valid steps).
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Does not retain `easing`.
@thread any-thread

#### `lnv_ease_eval`

```c
LNV_API float lnv_ease_eval(const LnvEasing *easing, float t);
```

Evaluate an easing curve at normalized time `t` (clamped to [0, 1]; NaN -> 0).
Output may overshoot [0, 1] for cubic-bezier curves with y1/y2 outside [0, 1].
Invalid `easing` asserts in Debug builds and falls back to linear in Release builds.
@return Evaluated easing output.
@ownership Does not retain `easing`.
@thread any-thread

### Analytical Damped Spring

#### `LnvSpringParams`

```c
typedef struct LnvSpringParams {
    float mass;          /* > 0; 0 -> default 1.0 */
    float stiffness;     /* > 0; 0 -> default 180.0 (N/m) */
    float damping;       /* > 0; 0 -> critical damping 2 * sqrt(stiffness * mass) */
    float rest_delta;    /* displacement threshold for settled; <= 0 -> default 1e-3f */
    float rest_velocity; /* velocity threshold (units/s) for settled; <= 0 -> default 1e-3f */
} LnvSpringParams;
```

#### `LnvSpringSample`

```c
typedef struct LnvSpringSample {
    float value;
    float velocity;      /* units per second */
    bool settled;        /* true when |value - target| <= rest_delta && |velocity| <= rest_velocity */
} LnvSpringSample;
```

#### `lnv_spring_from_ratio`

```c
LNV_API LnvSpringParams lnv_spring_from_ratio(float damping_ratio, float stiffness);
```

Build spring parameters from damping ratio `damping_ratio` (> 0; <1 underdamped, 1 critical,
>1 overdamped) and `stiffness` (> 0) with mass = 1.0.
@return Populated LnvSpringParams value.
@ownership Pure value return; no heap ownership.
@thread any-thread

#### `lnv_spring_validate`

```c
LNV_API LnvResult lnv_spring_validate(const LnvSpringParams *params);
```

Validate spring parameters (finite values; mass/stiffness/damping >= 0; rest thresholds finite).
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Does not retain `params`.
@thread any-thread

#### `lnv_spring_eval`

```c
LNV_API void lnv_spring_eval(const LnvSpringParams *params, float from, float target, float velocity0,
                             double t_sec, LnvSpringSample *out);
```

Analytically evaluate a 1D damped spring at elapsed time `t_sec` (>= 0) starting from
`(from, velocity0)` toward `target`. Handles underdamped, critically damped, and overdamped
regimes in double precision. When `settled` is true, `out->value` snaps to `target` and
`out->velocity` snaps to 0.
@return Writes result into `*out` (no-op if `out == NULL`).
@ownership Does not retain `params` or `out`.
@thread any-thread

### Typed Values, 2D Transform & Color Interpolation

#### `LnvAnimValueType`

```c
typedef uint32_t LnvAnimValueType;
```

```c
#define LNV_ANIM_VALUE_FLOAT        0u
#define LNV_ANIM_VALUE_VEC2         1u
#define LNV_ANIM_VALUE_VEC3         2u
#define LNV_ANIM_VALUE_VEC4         3u
#define LNV_ANIM_VALUE_COLOR        4u  /* LnvColor (linear RGBA floats, straight alpha) */
#define LNV_ANIM_VALUE_TRANSFORM_2D 5u  /* decomposed LnvTransform2D */
#define LNV_ANIM_VALUE_DISCRETE_I32 6u  /* enum / bool / index; step interpolation only */
```

#### `LnvAnimColorSpace`

```c
typedef uint32_t LnvAnimColorSpace;
```

```c
#define LNV_ANIM_COLOR_OKLAB        0u  /* default; perceptual OKLab L/a/b + alpha (01-time-and-clocks §7.1) */
#define LNV_ANIM_COLOR_SRGB         1u  /* sRGB-encoded space, matching Render2D gradients (RFC-0007) & CSS */
#define LNV_ANIM_COLOR_LINEAR_SRGB  2u  /* linear sRGB RGBA */
```

#### `LnvTransform2D`

```c
typedef struct LnvTransform2D {
    LnvVec2 translate;
    float rotation_rad;
    LnvVec2 scale;
    float skew_x;
} LnvTransform2D;
```

Decomposed 2D affine transform: T(translate) * R(rotation_rad) * SkewX(skew_x) * S(scale),
where `skew_x` is the horizontal shear factor ([[1, skew_x, 0], [0, 1, 0], [0, 0, 1]]).

#### `lnv_transform2d_identity`

```c
LNV_INLINE LnvTransform2D lnv_transform2d_identity(void)
;
```

#### `lnv_transform2d_to_mat3`

```c
LNV_API LnvMat3 lnv_transform2d_to_mat3(LnvTransform2D tr);
```

Compose a decomposed 2D transform into Core's column-major LnvMat3.
@return Composed 3x3 affine matrix.
@ownership Pure value return; no heap ownership.
@thread any-thread

#### `LnvAnimValue`

```c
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
```

#### `lnv_anim_value_f32`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_f32(float x)
;
```

#### `lnv_anim_value_vec2`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_vec2(LnvVec2 v)
;
```

#### `lnv_anim_value_vec3`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_vec3(LnvVec3 v)
;
```

#### `lnv_anim_value_vec4`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_vec4(LnvVec4 v)
;
```

#### `lnv_anim_value_color`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_color(LnvColor linear_rgba)
;
```

#### `lnv_anim_value_color8`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_color8(LnvColor8 srgb)
;
```

#### `lnv_anim_value_transform2d`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_transform2d(LnvTransform2D tr)
;
```

#### `lnv_anim_value_i32`

```c
LNV_INLINE LnvAnimValue lnv_anim_value_i32(int32_t v)
;
```

#### `lnv_anim_value_lerp`

```c
LNV_API LnvAnimValue lnv_anim_value_lerp(const LnvAnimValue *a, const LnvAnimValue *b, float t,
                                         LnvAnimColorSpace color_space);
```

Interpolate between two values of the same type at factor `t` (may be outside [0, 1] for
overshooting cubic-bezier or spring curves).
- COLOR: interpolated in `color_space` (OKLab, sRGB-encoded, or linear sRGB) using
  premultiplied-alpha coordinates in all three spaces; output is straight linear LnvColor.
- DISCRETE_I32: returns `a` for t < 0.5f and `b` for t >= 0.5f (t >= 1.0f always returns `b`).
- Type mismatch: asserts in Debug builds and returns `*a`.
@return Interpolated LnvAnimValue.
@ownership Does not retain `a` or `b`.
@thread any-thread

### Keyframe Tracks

```c
#define LNV_ANIM_MAX_KEYFRAMES 1024u
```

#### `LnvKeyframe`

```c
typedef struct LnvKeyframe {
    float time_norm;       /* normalized position in [0.0, 1.0]; monotonically non-decreasing */
    LnvAnimValue value;    /* all keyframes in a track must share the same value.type */
    LnvEasing easing;      /* easing applied to the segment [this keyframe -> next keyframe] */
} LnvKeyframe;
```

#### `LnvAnimTrack`

```c
typedef struct LnvAnimTrack {
    const LnvKeyframe *keyframes; /* borrowed; must remain valid during validate/sample */
    uint32_t keyframe_count;      /* 2 .. LNV_ANIM_MAX_KEYFRAMES */
    LnvAnimColorSpace color_space;
} LnvAnimTrack;
```

#### `lnv_anim_track_validate`

```c
LNV_API LnvResult lnv_anim_track_validate(const LnvAnimTrack *track);
```

Validate a keyframe track (count in [2, LNV_ANIM_MAX_KEYFRAMES], timestamps finite in [0, 1]
starting at 0.0 and ending at 1.0, uniform valid value types with finite components, valid
segment easings and color space).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED (> LNV_ANIM_MAX_KEYFRAMES).
@ownership Does not retain `track` or `track->keyframes`.
@thread any-thread

#### `lnv_anim_track_sample`

```c
LNV_API LnvResult lnv_anim_track_sample(const LnvAnimTrack *track, float t_norm, LnvAnimValue *out_value);
```

Sample a validated track at normalized time `t_norm` (clamped to [0, 1]) via O(log N) binary
search with zero heap allocations. For duplicate timestamps, evaluates at the right-most
keyframe with time_norm <= t_norm.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Does not retain `track` or `out_value`.
@thread any-thread

### Multi-Clock Property Animation Driver

#### `LnvAnimClock`

```c
typedef uint32_t LnvAnimClock;
```

```c
#define LNV_ANIM_CLOCK_UI         0u  /* Display clock D (t_present in H ns) */
#define LNV_ANIM_CLOCK_CONTENT    1u  /* Audio/Media content clock C(t_present) in ns */
#define LNV_ANIM_CLOCK_SIMULATION 2u  /* Fixed-step game simulation clock S in ns */
#define LNV_ANIM_CLOCK_MANUAL     3u  /* Explicit manual/scrubbing clock in ns */
#define LNV_ANIM_CLOCK_COUNT      4u
```

#### `LnvAnimState`

```c
typedef uint32_t LnvAnimState;
```

```c
#define LNV_ANIM_STATE_IDLE      0u  /* Created with START_PAUSED, never stepped */
#define LNV_ANIM_STATE_DELAYED   1u  /* Waiting for delay_ns to elapse */
#define LNV_ANIM_STATE_RUNNING   2u  /* Actively advancing */
#define LNV_ANIM_STATE_PAUSED    3u  /* Frozen at current local time */
#define LNV_ANIM_STATE_FINISHED  4u  /* Reached end (or spring settled) */
#define LNV_ANIM_STATE_CANCELLED 5u  /* Cancelled explicitly via lnv_anim_cancel */
#define LNV_ANIM_STATE_INVALID   6u  /* Invalid or stale handle (returned by lnv_anim_state) */
```

#### `LnvAnimDirection`

```c
typedef uint32_t LnvAnimDirection;
```

```c
#define LNV_ANIM_DIR_NORMAL            0u
#define LNV_ANIM_DIR_REVERSE           1u
#define LNV_ANIM_DIR_ALTERNATE         2u
#define LNV_ANIM_DIR_ALTERNATE_REVERSE 3u
```

#### `LnvAnimFillMode`

```c
typedef uint32_t LnvAnimFillMode;
```

```c
#define LNV_ANIM_FILL_NONE      0u  /* Outside active window, does not hold boundary value */
#define LNV_ANIM_FILL_FORWARDS  1u  /* Holds final value after FINISHED until destroyed */
#define LNV_ANIM_FILL_BACKWARDS 2u  /* Emits initial value during DELAYED */
#define LNV_ANIM_FILL_BOTH      3u
```

```c
#define LNV_ANIM_REPEAT_INFINITE UINT32_MAX
```

```c
#define LNV_ANIM_ESSENTIAL       0x1u  /* Preserved under reduced motion (progress/spinner) */
#define LNV_ANIM_AUTO_DESTROY    0x2u  /* Recycle handle automatically after FINISHED/CANCELLED callback */
#define LNV_ANIM_START_PAUSED    0x4u  /* Start in IDLE until lnv_anim_play/resume */
#define LNV_ANIM_SPRING          0x8u  /* Use desc->spring analytical solver instead of duration/easing */
#define LNV_ANIM_ABSOLUTE_CLOCK 0x10u  /* Anchor at desc->start_time_ns on the bound clock (e.g. CONTENT) */
```

Animation creation flags

#### `LnvAnimCallbackInfo`

```c
typedef struct LnvAnimCallbackInfo {
    LnvAnim anim;
    uint64_t target_id;   /* opaque to Animation (e.g. LnvNode.id in UI) */
    uint32_t prop_id;     /* opaque to Animation (e.g. LnvPropId in UI) */
    LnvAnimState state;
    LnvAnimValue value;   /* current sampled value (valid on update & finish) */
} LnvAnimCallbackInfo;
```

#### `LnvAnimCallbackFn`

```c
typedef void (*LnvAnimCallbackFn)(const LnvAnimCallbackInfo *info, void *user);
```

#### `LnvAnimDriverDesc`

```c
typedef struct LnvAnimDriverDesc {
    uint32_t size;             /* = sizeof(LnvAnimDriverDesc) */
    uint32_t initial_capacity; /* pre-allocated handle slots; 0 = 64 */
    uint32_t flags;            /* reserved; must be 0 */
} LnvAnimDriverDesc;
```

#### `lnv_anim_driver_desc_default`

```c
LNV_INLINE LnvAnimDriverDesc lnv_anim_driver_desc_default(void)
;
```

#### `lnv_anim_driver_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_anim_driver_create(LnvContext *ctx, const LnvAnimDriverDesc *desc,
                                                        LnvAnimDriver **out_driver);
```

Create an animation driver belonging to `ctx`'s owner thread.
@param desc NULL = defaults.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_driver`; destroy with lnv_anim_driver_destroy before lnv_context_destroy.
@thread owner-thread

#### `lnv_anim_driver_destroy`

```c
LNV_API void lnv_anim_driver_destroy(LnvAnimDriver *driver);
```

Destroy driver and all remaining animations without invoking callbacks. Accepts NULL.
Must NOT be called from inside a driver callback (logs error in Release, asserts in Debug).
@return None.
@ownership Releases `driver` and all owned animation state.
@thread owner-thread

#### `lnv_anim_driver_set_reduced_motion`

```c
LNV_API void lnv_anim_driver_set_reduced_motion(LnvAnimDriver *driver, bool reduced);
```

Toggle system "reduced motion" preference (01-time-and-clocks.md §7.4).
When true, non-essential animations (without LNV_ANIM_ESSENTIAL) treat effective delay and
duration as 0 and complete on the next step, still delivering their final value and FINISHED callback.
@return None.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_reduced_motion`

```c
LNV_API bool lnv_anim_driver_reduced_motion(const LnvAnimDriver *driver);
```

Query the current reduced-motion setting of `driver` (false if `driver == NULL`).
@return true if reduced motion is enabled.
@ownership Borrows `driver`.
@thread owner-thread

#### `LnvAnimDesc`

```c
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
```

#### `lnv_anim_desc_default`

```c
LNV_INLINE LnvAnimDesc lnv_anim_desc_default(void)
;
```

#### `lnv_anim_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_anim_create(LnvAnimDriver *driver, const LnvAnimDesc *desc, LnvAnim *out_anim);
```

Create an animation in `driver`. Starts immediately (RUNNING or DELAYED) unless
LNV_ANIM_START_PAUSED is set. Safe to call from inside a driver callback.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_anim` unless LNV_ANIM_AUTO_DESTROY is set; destroy with lnv_anim_destroy.
@thread owner-thread

#### `lnv_anim_destroy`

```c
LNV_API void lnv_anim_destroy(LnvAnimDriver *driver, LnvAnim anim);
```

Destroy an animation handle immediately without firing on_cancel. Accepts invalid/stale handles.
Safe to call from inside a driver callback (slot reclamation is deferred until step returns).
@return None.
@ownership Releases the animation slot in `driver`.
@thread owner-thread

#### `lnv_anim_play`

```c
LNV_API LnvResult lnv_anim_play(LnvAnimDriver *driver, LnvAnim anim);
```

Start or restart an animation from local time 0.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_pause`

```c
LNV_API LnvResult lnv_anim_pause(LnvAnimDriver *driver, LnvAnim anim);
```

Pause a RUNNING or DELAYED animation, preserving local progress and spring velocity.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_resume`

```c
LNV_API LnvResult lnv_anim_resume(LnvAnimDriver *driver, LnvAnim anim);
```

Resume a PAUSED or IDLE animation seamlessly from the current clock time.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_cancel`

```c
LNV_API LnvResult lnv_anim_cancel(LnvAnimDriver *driver, LnvAnim anim);
```

Cancel an animation: transitions to CANCELLED, synchronously invokes `on_cancel`, and recycles
the handle if LNV_ANIM_AUTO_DESTROY is set.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`; recycles `anim` when LNV_ANIM_AUTO_DESTROY is set.
@thread owner-thread

#### `lnv_anim_finish`

```c
LNV_API LnvResult lnv_anim_finish(LnvAnimDriver *driver, LnvAnim anim);
```

Jump an animation to its final value, synchronously invoking `on_update` and `on_complete`,
transitioning to FINISHED (and recycling the handle if LNV_ANIM_AUTO_DESTROY is set).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`; recycles `anim` when LNV_ANIM_AUTO_DESTROY is set.
@thread owner-thread

#### `lnv_anim_seek`

```c
LNV_API LnvResult lnv_anim_seek(LnvAnimDriver *driver, LnvAnim anim, int64_t local_time_ns);
```

Seek local elapsed time (in ns, >= 0); updates sampled value and synchronously invokes `on_update`.
Animations created with LNV_ANIM_ABSOLUTE_CLOCK return LNV_ERR_UNSUPPORTED (scrub them via clock
`generation` discontinuities in lnv_anim_driver_step_clock instead).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_UNSUPPORTED, or
        LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_set_speed`

```c
LNV_API LnvResult lnv_anim_set_speed(LnvAnimDriver *driver, LnvAnim anim, float speed);
```

Change playback speed multiplier (> 0) without a discontinuous jump in the current value.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_retarget`

```c
LNV_API LnvResult lnv_anim_retarget(LnvAnimDriver *driver, LnvAnim anim, const LnvAnimValue *new_to,
                                    int64_t new_duration_ns);
```

Retarget a from->to or spring animation to `new_to` (same value type):
- Spring: preserves exact instantaneous `(value, velocity)` and resets t = 0 toward `new_to`.
- Timed from->to: sets `from = current_value`, `to = new_to`, resets local time to 0; updates
  duration if `new_duration_ns > 0`, otherwise keeps existing duration.
Keyframe-track animations return LNV_ERR_UNSUPPORTED.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@ownership Does not retain `new_to`.
@thread owner-thread

#### `lnv_anim_state`

```c
LNV_API LnvAnimState lnv_anim_state(const LnvAnimDriver *driver, LnvAnim anim);
```

Query current animation state (returns LNV_ANIM_STATE_INVALID for invalid or stale handles).
@return LnvAnimState value.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_get_value`

```c
LNV_API LnvResult lnv_anim_get_value(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value);
```

Read the current sampled value of `anim`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Does not retain `out_value`.
@thread owner-thread

#### `lnv_anim_progress`

```c
LNV_API float lnv_anim_progress(const LnvAnimDriver *driver, LnvAnim anim);
```

Normalized progress in [0, 1] of the current iteration (0.0f for invalid or stale handles).
@return Progress in [0, 1].
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_step_clock`

```c
LNV_API LnvResult lnv_anim_driver_step_clock(LnvAnimDriver *driver, LnvAnimClock clock, int64_t time_ns,
                                             uint32_t generation);
```

Advance all animations bound to `clock` to `time_ns` (with clock discontinuity `generation`).
Zero heap allocations in steady state. Calling reentrantly from inside a callback on the same
driver returns LNV_ERR_PRECONDITION and asserts in Debug builds.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_step`

```c
LNV_API LnvResult lnv_anim_driver_step(LnvAnimDriver *driver, int64_t ui_time_ns);
```

Convenience wrapper: lnv_anim_driver_step_clock(driver, LNV_ANIM_CLOCK_UI, ui_time_ns, 0u).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_is_active`

```c
LNV_API bool lnv_anim_driver_is_active(const LnvAnimDriver *driver, LnvAnimClock clock);
```

Return true iff at least one animation bound to `clock` is RUNNING (DELAYED does NOT count as
active; invalid `clock` returns false).
@return true if `clock` has at least one RUNNING animation.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_next_deadline_ns`

```c
LNV_API int64_t lnv_anim_driver_next_deadline_ns(const LnvAnimDriver *driver, LnvAnimClock clock);
```

Return the earliest future `time_ns` on `clock` when a DELAYED animation will become RUNNING
(or INT64_MAX if none; if a RUNNING animation exists on `clock`, returns that clock's last_time_ns).
Calling on the wrong thread logs an error (asserts in Debug) and returns 0 so callers wake
immediately rather than stalling on INT64_MAX.
@return Deadline timestamp in ns, INT64_MAX if idle, or 0 on wrong thread.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_count`

```c
LNV_API uint32_t lnv_anim_driver_count(const LnvAnimDriver *driver);
```

Return the number of live animation handles in `driver` (0 if `driver == NULL`).
@return Live handle count.
@ownership Borrows `driver`.
@thread owner-thread

### Storyboard & Timeline Orchestration (T4-ANIM-02, RFC-0016, @stability experimental)

```c
#define LNV_HANDLE_TAG_TIMELINE 0x72u
```

Generational handle type tag for LnvTimeline (07-memory-and-lifetime.md §1: 0x70-0x7F).

#### `LnvStoryboardBuilder`

```c
typedef struct LnvStoryboardBuilder LnvStoryboardBuilder;
```

#### `LnvStoryboard`

```c
typedef struct LnvStoryboard LnvStoryboard;
```

#### `LnvTimeline`

```c
typedef struct LnvTimeline {
    uint64_t id;
} LnvTimeline;
```

#### `lnv_timeline_is_null`

```c
LNV_INLINE bool lnv_timeline_is_null(LnvTimeline tl);
```

```c
#define LNV_TIMELINE_GROUP_ROOT           0u
#define LNV_TIMELINE_DURATION_INFINITE    INT64_MAX
```

```c
#define LNV_TIMELINE_MAX_DEPTH            16u     /* root is depth 0; max nested group depth */
#define LNV_TIMELINE_MAX_GROUPS           256u    /* total groups including root */
#define LNV_TIMELINE_MAX_TRACKS           4096u   /* total property tracks per storyboard */
#define LNV_TIMELINE_MAX_MARKERS          4096u   /* total markers per storyboard */
#define LNV_TIMELINE_MAX_TOTAL_KEYFRAMES  65536u  /* sum of keyframes across all tracks */
#define LNV_TIMELINE_MAX_MARKER_NAME_LEN  128u    /* max UTF-8 byte length (excluding NUL) */
#define LNV_TIMELINE_MAX_TARGET_BINDINGS  4096u   /* max target_ids entries on lnv_timeline_create */
#define LNV_TIMELINE_MAX_MARKERS_PER_STEP 256u    /* hard cap per timeline per single step/seek */
```

#### `LnvTimelineGroupKind`

```c
typedef uint32_t LnvTimelineGroupKind;
```

```c
#define LNV_TIMELINE_GROUP_PARALLEL 0u  /* All direct children start at parent t=0 + child.offset_ns */
#define LNV_TIMELINE_GROUP_SERIAL   1u  /* Direct child i starts at child[i-1].end_ns + child[i].offset_ns */
```

#### `LnvStoryboardBuilderDesc`

```c
typedef struct LnvStoryboardBuilderDesc {
    uint32_t size;                     /* = sizeof(LnvStoryboardBuilderDesc) */
    LnvTimelineGroupKind root_kind;    /* default LNV_TIMELINE_GROUP_PARALLEL (0) */
    int64_t root_min_duration_ns;      /* >= 0; guarantees minimum single-iteration span of root */
    uint32_t root_repeat_count;        /* 0 = once; N = N+1 iterations; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection root_direction;   /* LNV_ANIM_DIR_* */
    LnvAnimFillMode root_fill_mode;    /* LNV_ANIM_FILL_* (default LNV_ANIM_FILL_NONE) */
    float root_speed;                  /* 0.0f -> 1.0f; must be finite and > 0 */
    uint32_t flags;                    /* reserved; must be 0 */
} LnvStoryboardBuilderDesc;
```

#### `lnv_storyboard_builder_desc_default`

```c
LNV_INLINE LnvStoryboardBuilderDesc lnv_storyboard_builder_desc_default(void)
;
```

#### `LnvTimelineGroupDesc`

```c
typedef struct LnvTimelineGroupDesc {
    uint32_t size;                     /* = sizeof(LnvTimelineGroupDesc) */
    uint32_t parent_group;             /* parent group ID (LNV_TIMELINE_GROUP_ROOT = 0) */
    LnvTimelineGroupKind kind;         /* PARALLEL or SERIAL */
    int64_t offset_ns;                 /* >= 0; delay relative to scheduled start in parent */
    int64_t min_duration_ns;           /* >= 0; minimum single-iteration intrinsic duration */
    uint32_t repeat_count;             /* 0 = once; N = N+1 iterations; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection direction;        /* LNV_ANIM_DIR_* */
    LnvAnimFillMode fill_mode;         /* LNV_ANIM_FILL_* */
    float speed;                       /* 0.0f -> 1.0f; must be finite and > 0 */
    uint32_t flags;                    /* reserved; must be 0 */
} LnvTimelineGroupDesc;
```

#### `lnv_timeline_group_desc_default`

```c
LNV_INLINE LnvTimelineGroupDesc lnv_timeline_group_desc_default(void)
;
```

#### `LnvTimelineTrackDesc`

```c
typedef struct LnvTimelineTrackDesc {
    uint32_t size;                     /* = sizeof(LnvTimelineTrackDesc) */
    uint32_t parent_group;             /* parent group ID (LNV_TIMELINE_GROUP_ROOT = 0) */

    /* Logical target binding: resolved at LnvTimeline instantiation via target_ids[target_slot] */
    uint32_t target_slot;              /* opaque logical slot index (e.g. 0 = bg, 1 = title) */
    uint32_t prop_id;                  /* opaque caller property tag (e.g. LnvPropId) */

    /* Value source: either (keyframes != NULL && keyframe_count >= 2) OR (from -> to).
     * Springs are not supported inside Storyboard tracks. */
    LnvAnimValue from;
    LnvAnimValue to;
    const LnvKeyframe *keyframes;      /* copied into builder; caller may free immediately */
    uint32_t keyframe_count;           /* 0 (use from->to) or 2..LNV_ANIM_MAX_KEYFRAMES */
    LnvAnimColorSpace color_space;     /* LNV_ANIM_COLOR_* (default OKLAB = 0) */

    /* Local timing within parent_group */
    int64_t offset_ns;                 /* >= 0; delay relative to scheduled start in parent */
    int64_t duration_ns;               /* >= 0; single-iteration duration (0 snaps immediately) */
    LnvEasing easing;                  /* used for from->to; ignored when keyframes are provided */
    uint32_t repeat_count;             /* 0 = once; N = N+1; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection direction;        /* LNV_ANIM_DIR_* */
    LnvAnimFillMode fill_mode;         /* LNV_ANIM_FILL_* */
    float speed;                       /* 0.0f -> 1.0f; must be finite and > 0 */
    uint32_t flags;                    /* reserved; must be 0 */
} LnvTimelineTrackDesc;
```

#### `lnv_timeline_track_desc_default`

```c
LNV_INLINE LnvTimelineTrackDesc lnv_timeline_track_desc_default(void)
;
```

#### `LnvTimelineMarkerDesc`

```c
typedef struct LnvTimelineMarkerDesc {
    uint32_t size;                     /* = sizeof(LnvTimelineMarkerDesc) */
    uint32_t parent_group;             /* group whose single-iteration local time this marker sits on */
    int64_t time_ns;                   /* >= 0; position within parent_group's single iteration */
    uint32_t marker_id;                /* opaque caller numeric ID */
    const char *name;                  /* optional UTF-8 name (<= 128 bytes); copied on add; NULL -> "" */
    uint64_t payload;                  /* opaque caller payload (e.g. lyric/cue index) */
} LnvTimelineMarkerDesc;
```

#### `lnv_timeline_marker_desc_default`

```c
LNV_INLINE LnvTimelineMarkerDesc lnv_timeline_marker_desc_default(void)
;
```

#### `lnv_storyboard_builder_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_storyboard_builder_create(LnvContext *ctx,
                                                               const LnvStoryboardBuilderDesc *desc,
                                                               LnvStoryboardBuilder **out_builder);
```

Create a mutable storyboard builder associated with `ctx`.
@param desc NULL = default root group (PARALLEL, repeat_count=0, NORMAL, FILL_NONE, speed=1.0).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_builder`; destroy with lnv_storyboard_builder_destroy before lnv_context_destroy.
@thread any-thread

#### `lnv_storyboard_builder_destroy`

```c
LNV_API void lnv_storyboard_builder_destroy(LnvStoryboardBuilder *builder);
```

Destroy a storyboard builder (accepts NULL). Does not affect any LnvStoryboard already built.
@return None.
@ownership Releases `builder`.
@thread any-thread

#### `lnv_storyboard_builder_add_group`

```c
LNV_API LnvResult lnv_storyboard_builder_add_group(LnvStoryboardBuilder *builder,
                                                   const LnvTimelineGroupDesc *desc,
                                                   uint32_t *out_group_id);
```

Add a nested child group under `desc->parent_group`. Insertion order among sibling groups and
tracks determines SERIAL execution order and deterministic track dispatch order.
@param out_group_id Required; receives the assigned group ID (>= 1).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (depth/group cap), or LNV_ERR_OUT_OF_MEMORY.
@ownership Does not retain `desc`.
@thread any-thread

#### `lnv_storyboard_builder_add_track`

```c
LNV_API LnvResult lnv_storyboard_builder_add_track(LnvStoryboardBuilder *builder,
                                                   const LnvTimelineTrackDesc *desc,
                                                   uint32_t *out_track_index);
```

Add a property animation track under `desc->parent_group`.
Validates easing/keyframes/value types/timing immediately.
@param out_track_index Optional; receives the 0-based track index in the built storyboard.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Copies `desc->keyframes`; does not retain caller pointers.
@thread any-thread

#### `lnv_storyboard_builder_add_marker`

```c
LNV_API LnvResult lnv_storyboard_builder_add_marker(LnvStoryboardBuilder *builder,
                                                    const LnvTimelineMarkerDesc *desc,
                                                    uint32_t *out_marker_index);
```

Add a timeline marker attached to `desc->parent_group` at local single-iteration time `desc->time_ns`.
@param out_marker_index Optional; receives the 0-based marker registration index.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (invalid UTF-8 or negative time), LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Copies `desc->name`; does not retain caller pointers.
@thread any-thread

#### `lnv_storyboard_builder_build`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_storyboard_builder_build(LnvStoryboardBuilder *builder,
                                                              LnvStoryboard **out_storyboard);
```

Validate the full hierarchy, compute flattened group/track/marker schedules with overflow checks,
and compile an immutable reference-counted LnvStoryboard asset.
May be called multiple times or followed by lnv_storyboard_builder_destroy; builder remains usable.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (e.g. non-last infinite child in SERIAL, repeating/reversing
        an infinite group, infinite repeat on 0-duration node), LNV_ERR_LIMIT_EXCEEDED (duration overflow),
        or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns one reference to `*out_storyboard`; release with lnv_storyboard_release before lnv_context_destroy.
@thread any-thread

#### `lnv_storyboard_retain`

```c
LNV_API void lnv_storyboard_retain(LnvStoryboard *sb);
```

Increment atomic reference count of `sb` (NULL is a no-op).
@return None.
@ownership Acquires one shared reference to `sb`.
@thread any-thread

#### `lnv_storyboard_release`

```c
LNV_API void lnv_storyboard_release(LnvStoryboard *sb);
```

Decrement atomic reference count of `sb` and free at zero (NULL is a no-op).
@return None.
@ownership Releases one shared reference to `sb`.
@thread any-thread

#### `lnv_storyboard_duration_ns`

```c
LNV_API int64_t lnv_storyboard_duration_ns(const LnvStoryboard *sb);
```

Return total active duration of root group in ns, or LNV_TIMELINE_DURATION_INFINITE (0 if `sb == NULL`).
@return Total duration in ns.
@ownership Borrows `sb`.
@thread any-thread

#### `lnv_storyboard_iteration_duration_ns`

```c
LNV_API int64_t lnv_storyboard_iteration_duration_ns(const LnvStoryboard *sb);
```

Return single-iteration intrinsic duration of root group in ns, or LNV_TIMELINE_DURATION_INFINITE (0 if NULL).
@return Single-iteration duration in ns.
@ownership Borrows `sb`.
@thread any-thread

#### `lnv_storyboard_group_count`

```c
LNV_API uint32_t lnv_storyboard_group_count(const LnvStoryboard *sb);
```

Return number of groups (including root) in `sb` (0 if NULL).
@return Group count.
@ownership Borrows `sb`.
@thread any-thread

#### `lnv_storyboard_track_count`

```c
LNV_API uint32_t lnv_storyboard_track_count(const LnvStoryboard *sb);
```

Return number of property tracks in `sb` (0 if NULL).
@return Track count.
@ownership Borrows `sb`.
@thread any-thread

#### `lnv_storyboard_marker_count`

```c
LNV_API uint32_t lnv_storyboard_marker_count(const LnvStoryboard *sb);
```

Return number of markers in `sb` (0 if NULL).
@return Marker count.
@ownership Borrows `sb`.
@thread any-thread

#### `LnvTimelineMarkerInfo`

```c
typedef struct LnvTimelineMarkerInfo {
    uint32_t marker_index;
    uint32_t parent_group;
    int64_t time_ns;                   /* local single-iteration time within parent_group */
    uint32_t marker_id;
    const char *name;                  /* borrowed from LnvStoryboard; valid while sb is alive */
    uint64_t payload;
} LnvTimelineMarkerInfo;
```

#### `lnv_storyboard_marker_info`

```c
LNV_API LnvResult lnv_storyboard_marker_info(const LnvStoryboard *sb, uint32_t marker_index,
                                             LnvTimelineMarkerInfo *out_info);
```

Query metadata of marker `marker_index` (< lnv_storyboard_marker_count).
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Returned `out_info->name` is borrowed from `sb` and valid while `sb` is alive.
@thread any-thread

#### `LnvTimelineTrackPhase`

```c
typedef uint32_t LnvTimelineTrackPhase;
```

```c
#define LNV_TIMELINE_TRACK_INACTIVE       0u /* Outside active window and not held by fill_mode */
#define LNV_TIMELINE_TRACK_ACTIVE         1u /* Inside active window (including boundary t=0/D) */
#define LNV_TIMELINE_TRACK_FILL_BACKWARDS 2u /* Before active window, holding initial value */
#define LNV_TIMELINE_TRACK_FILL_FORWARDS  3u /* After active window, holding final value */
```

#### `lnv_storyboard_sample_track`

```c
LNV_API LnvResult lnv_storyboard_sample_track(const LnvStoryboard *sb, uint32_t track_index,
                                              int64_t time_ns, LnvTimelineTrackPhase *out_phase,
                                              LnvAnimValue *out_value);
```

Stateless pure evaluation of track `track_index` at root-local time `time_ns` (>= 0).
Zero heap allocations; suitable for offline export, Studio scrub preview, and determinism tests.
When `*out_phase == LNV_TIMELINE_TRACK_INACTIVE`, `*out_value` is zero-initialized.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Pure read-only query.
@thread any-thread

#### `LnvTimelineTrackEvent`

```c
typedef struct LnvTimelineTrackEvent {
    LnvTimeline timeline;
    uint32_t track_index;        /* 0-based index in storyboard */
    uint32_t target_slot;        /* logical slot from LnvTimelineTrackDesc */
    uint64_t target_id;          /* target_ids[target_slot] if in range, else default_target_id */
    uint32_t prop_id;            /* opaque property tag from LnvTimelineTrackDesc */
    LnvTimelineTrackPhase phase; /* ACTIVE / FILL_BACKWARDS / FILL_FORWARDS / INACTIVE */
    LnvAnimValue value;          /* valid unless phase == LNV_TIMELINE_TRACK_INACTIVE */
} LnvTimelineTrackEvent;
```

#### `LnvTimelineMarkerFlags`

```c
typedef uint32_t LnvTimelineMarkerFlags;
```

```c
#define LNV_TIMELINE_MARKER_REVERSE   0x1u /* Triggered during a reversed iteration of parent_group */
#define LNV_TIMELINE_MARKER_TRUNCATED 0x2u /* Per-step 256 cap exceeded; newest 256 kept, set on first event */
#define LNV_TIMELINE_MARKER_COALESCED 0x4u /* Intermediate complete cycles of a repeating group were skipped */
```

#### `LnvTimelineMarkerEvent`

```c
typedef struct LnvTimelineMarkerEvent {
    LnvTimeline timeline;
    uint32_t marker_index;       /* 0-based registration index in storyboard */
    uint32_t parent_group;       /* group owning this marker */
    uint32_t marker_id;          /* caller numeric ID */
    const char *name;            /* borrowed from LnvStoryboard; valid during callback */
    uint64_t payload;            /* caller payload */
    int64_t occurrence_time_ns;  /* root-timeline time at which this occurrence took place */
    uint32_t iteration;          /* 0-based iteration index of parent_group */
    LnvTimelineMarkerFlags flags;/* LNV_TIMELINE_MARKER_* */
    uint32_t dropped_count;      /* set on first delivered event when COALESCED and/or TRUNCATED occurred */
} LnvTimelineMarkerEvent;
```

#### `LnvTimelineStateEvent`

```c
typedef struct LnvTimelineStateEvent {
    LnvTimeline timeline;
    LnvAnimState state;          /* FINISHED or CANCELLED */
    int64_t local_time_ns;       /* current root-timeline elapsed time */
} LnvTimelineStateEvent;
```

#### `LnvTimelineTrackFn`

```c
typedef void (*LnvTimelineTrackFn)(const LnvTimelineTrackEvent *ev, void *user);
```

#### `LnvTimelineMarkerFn`

```c
typedef void (*LnvTimelineMarkerFn)(const LnvTimelineMarkerEvent *ev, void *user);
```

#### `LnvTimelineStateFn`

```c
typedef void (*LnvTimelineStateFn)(const LnvTimelineStateEvent *ev, void *user);
```

```c
#define LNV_TIMELINE_EXTERNAL_SYNC 0x20u /* Driven exclusively by lnv_timeline_sync_clock; excluded from step_clock / is_active / next_deadline_ns */
```

Additional LnvTimelineDesc::flags bit (non-overlapping with LNV_ANIM_* 0x1..0x10)

#### `LnvTimelineDesc`

```c
typedef struct LnvTimelineDesc {
    uint32_t size;                    /* = sizeof(LnvTimelineDesc) */
    LnvAnimClock clock;               /* default LNV_ANIM_CLOCK_UI (0); ignored when LNV_TIMELINE_EXTERNAL_SYNC is set */
    uint32_t flags;                   /* LNV_ANIM_ESSENTIAL | AUTO_DESTROY | START_PAUSED | ABSOLUTE_CLOCK | LNV_TIMELINE_EXTERNAL_SYNC */

    int64_t delay_ns;                 /* >= 0; instance-level initial delay before root t=0 */
    int64_t start_time_ns;            /* used only when LNV_ANIM_ABSOLUTE_CLOCK is set */
    float speed;                      /* 0.0f -> 1.0f; instance-level playback rate (> 0, finite) */

    /* Target binding table: maps track.target_slot -> target_id (copied on create).
     * When target_slot >= target_id_count (or target_ids == NULL), target_id falls back to default_target_id. */
    const uint64_t *target_ids;
    uint32_t target_id_count;         /* <= LNV_TIMELINE_MAX_TARGET_BINDINGS */
    uint64_t default_target_id;

    LnvTimelineTrackFn on_track_update; /* called when a track's phase or sampled value changes */
    LnvTimelineMarkerFn on_marker;      /* called in strict chronological order for crossed markers */
    LnvTimelineStateFn on_complete;     /* called once on transition to FINISHED */
    LnvTimelineStateFn on_cancel;       /* called once on transition to CANCELLED */
    void *user;                         /* borrowed until timeline is destroyed/cancelled/auto-destroyed */
} LnvTimelineDesc;
```

#### `lnv_timeline_desc_default`

```c
LNV_INLINE LnvTimelineDesc lnv_timeline_desc_default(void)
;
```

#### `LnvTimelineSeekMode`

```c
typedef uint32_t LnvTimelineSeekMode;
```

```c
#define LNV_TIMELINE_SEEK_SUPPRESS_MARKERS    0u /* default: jump without firing skipped markers */
#define LNV_TIMELINE_SEEK_FIRE_PASSED_MARKERS 1u /* forward seek fires markers in (old_t, new_t] */
```

#### `lnv_timeline_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_timeline_create(LnvAnimDriver *driver, LnvStoryboard *sb,
                                                     const LnvTimelineDesc *desc, LnvTimeline *out_tl);
```

Instantiate an immutable LnvStoryboard on `driver`. Retains `sb` until the timeline is destroyed.
Starts immediately (RUNNING or DELAYED) unless LNV_ANIM_START_PAUSED is set.
Pre-allocates per-track diff state so steady-state stepping performs zero heap allocations.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Retains `sb`; caller owns `*out_tl` unless LNV_ANIM_AUTO_DESTROY is set.
@thread owner-thread

#### `lnv_timeline_destroy`

```c
LNV_API void lnv_timeline_destroy(LnvAnimDriver *driver, LnvTimeline tl);
```

Destroy a timeline handle immediately (without firing on_cancel) and release its LnvStoryboard ref.
Safe to call from inside any driver callback (slot reclamation deferred until step returns).
Accepts invalid or stale handles.
@return None.
@ownership Releases the timeline slot in `driver` and its retained `LnvStoryboard` reference.
@thread owner-thread

#### `lnv_timeline_play`

```c
LNV_API LnvResult lnv_timeline_play(LnvAnimDriver *driver, LnvTimeline tl);
```

Start or restart a timeline from root local time 0 (resets marker cursor so markers at t=0 fire).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_pause`

```c
LNV_API LnvResult lnv_timeline_pause(LnvAnimDriver *driver, LnvTimeline tl);
```

Pause a RUNNING/DELAYED timeline, preserving exact local time and marker cursor.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_resume`

```c
LNV_API LnvResult lnv_timeline_resume(LnvAnimDriver *driver, LnvTimeline tl);
```

Resume a PAUSED or IDLE timeline seamlessly from the bound clock's current time.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_cancel`

```c
LNV_API LnvResult lnv_timeline_cancel(LnvAnimDriver *driver, LnvTimeline tl);
```

Transition to CANCELLED, fire on_cancel once (and auto-destroy if AUTO_DESTROY).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`; recycles `tl` when LNV_ANIM_AUTO_DESTROY is set.
@thread owner-thread

#### `lnv_timeline_finish`

```c
LNV_API LnvResult lnv_timeline_finish(LnvAnimDriver *driver, LnvTimeline tl);
```

Jump a finite-duration timeline to its end, deliver final track phases/values, suppress intermediate
markers, fire on_complete once, and transition to FINISHED.
Returns LNV_ERR_PRECONDITION if the storyboard has infinite duration.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`; recycles `tl` when LNV_ANIM_AUTO_DESTROY is set.
@thread owner-thread

#### `lnv_timeline_seek`

```c
LNV_API LnvResult lnv_timeline_seek(LnvAnimDriver *driver, LnvTimeline tl, int64_t local_time_ns,
                                    LnvTimelineSeekMode seek_mode);
```

Seek root local time to `local_time_ns` (>= 0). Synchronously evaluates all tracks (delivering
INACTIVE clears first, then ACTIVE/FILL updates) and handles markers according to `seek_mode`.
For backward seeks (`local_time_ns < prev_time_ns`), markers are never fired regardless of `seek_mode`,
and the marker cursor moves cleanly to `local_time_ns`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_set_speed`

```c
LNV_API LnvResult lnv_timeline_set_speed(LnvAnimDriver *driver, LnvTimeline tl, float speed);
```

Change instance-level playback speed (> 0, finite) without discontinuous jump in local time.
For LNV_ANIM_ABSOLUTE_CLOCK timelines with an observed clock sample, re-anchors `start_time_ns`
so elapsed time stays continuous across subsequent generation jumps.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_sync_clock`

```c
LNV_API LnvResult lnv_timeline_sync_clock(LnvAnimDriver *driver, LnvTimeline tl, int64_t time_ns,
                                          uint32_t generation);
```

Drive a single LNV_TIMELINE_EXTERNAL_SYNC timeline directly from an external clock observation
`(time_ns, generation)` without advancing other timelines on `driver`.
Returns LNV_ERR_PRECONDITION if `tl` lacks LNV_TIMELINE_EXTERNAL_SYNC or on reentrant callback call.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_state`

```c
LNV_API LnvAnimState lnv_timeline_state(const LnvAnimDriver *driver, LnvTimeline tl);
```

Query current timeline state (returns LNV_ANIM_STATE_INVALID for invalid/stale handles).
@return LnvAnimState value.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_timeline_time_ns`

```c
LNV_API int64_t lnv_timeline_time_ns(const LnvAnimDriver *driver, LnvTimeline tl);
```

Query current root-local elapsed time in ns (0 for invalid/stale handles).
@return Root-local elapsed time in ns.
@ownership Borrows `driver`.
@thread owner-thread

#### `lnv_anim_driver_timeline_count`

```c
LNV_API uint32_t lnv_anim_driver_timeline_count(const LnvAnimDriver *driver);
```

Return live timeline handle count in `driver` (0 if NULL).
@return Live timeline count.
@ownership Borrows `driver`.
@thread owner-thread
