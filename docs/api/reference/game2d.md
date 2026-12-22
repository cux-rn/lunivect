# Module `game2d`

Generated from the headers below; do not edit.

## `lunivect/game2d.h`

Lunivect Game2D - fixed-step simulation loop, timestamp-preserving input/action map,
Camera2D, parallax Scene, Sprite/Atlas/Nine-Patch/FrameAnim batching, TileMap, CPU particle
emitter, deterministic 2D SAT collision & uniform spatial grid, async scene-scoped assets,
and optional 2D SFX pool (T4-G2D-01, RFC-0020).
SPDX-License-Identifier: MIT

All rendering is submitted through Render2D (`LnvCanvas`); Game2D creates no standalone GPU
pipelines or shaders. Optional `LnvG2dSfxPool` is compiled only when `LNV_HAS_AUDIO` is defined.
@stability experimental

```c
#define LNV_HANDLE_TAG_G2D_ATLAS   0x81u
#define LNV_HANDLE_TAG_G2D_ANIM    0x82u
#define LNV_HANDLE_TAG_G2D_TILEMAP 0x83u
#define LNV_HANDLE_TAG_G2D_EMITTER 0x84u
#define LNV_HANDLE_TAG_G2D_SCENE   0x85u
#define LNV_HANDLE_TAG_G2D_ASSET   0x86u
```

---- Handle type tags (docs/architecture/07-memory-and-lifetime.md §1, 0x80..0x8F) ------

#### `LnvG2dWorld`

```c
typedef struct LnvG2dWorld       LnvG2dWorld;
```

---- System objects (opaque pointers) & Generational entity handles ({0} = null) --------

#### `LnvG2dInput`

```c
typedef struct LnvG2dInput       LnvG2dInput;
```

#### `LnvG2dAssets`

```c
typedef struct LnvG2dAssets      LnvG2dAssets;
```

#### `LnvG2dSpatialGrid`

```c
typedef struct LnvG2dSpatialGrid LnvG2dSpatialGrid;
```

#### `LnvG2dSfxPool`

```c
typedef struct LnvG2dSfxPool     LnvG2dSfxPool;
```

#### `LnvG2dAtlas`

```c
typedef struct LnvG2dAtlas   { uint64_t id; } LnvG2dAtlas;
```

#### `LnvG2dAnim`

```c
typedef struct LnvG2dAnim    { uint64_t id; } LnvG2dAnim;
```

#### `LnvG2dTileMap`

```c
typedef struct LnvG2dTileMap { uint64_t id; } LnvG2dTileMap;
```

#### `LnvG2dEmitter`

```c
typedef struct LnvG2dEmitter { uint64_t id; } LnvG2dEmitter;
```

#### `LnvG2dScene`

```c
typedef struct LnvG2dScene   { uint64_t id; } LnvG2dScene;
```

#### `LnvG2dAsset`

```c
typedef struct LnvG2dAsset   { uint64_t id; } LnvG2dAsset;
```

#### `LnvG2dSfx`

```c
typedef struct LnvG2dSfx     { uint64_t id; } LnvG2dSfx;
```

### 1. Fixed-step simulation loop (RFC-0020 §3)

#### `LnvG2dLoopDesc`

```c
typedef struct LnvG2dLoopDesc {
    uint32_t size;                /* = sizeof(LnvG2dLoopDesc) */
    int64_t  fixed_dt_ns;         /* simulation step duration (> 0; e.g. 4166667 for 240 Hz) */
    int64_t  max_frame_dt_ns;     /* clamp huge frame deltas (spiral-of-death guard); 0 = 100 ms */
    uint32_t max_steps_per_frame; /* 0 = 8; clamped [1, 64] */
} LnvG2dLoopDesc;
```

#### `lnv_g2d_loop_desc_default`

```c
LNV_INLINE LnvG2dLoopDesc lnv_g2d_loop_desc_default(void)
;
```

#### `LnvG2dLoop`

```c
typedef struct LnvG2dLoop {
    int64_t  fixed_dt_ns;
    int64_t  max_frame_dt_ns;
    uint32_t max_steps_per_frame;
    bool     initialized;
    int64_t  last_time_ns;
    int64_t  accumulator_ns;
    int64_t  sim_time_ns;         /* total simulated time = tick_index * fixed_dt_ns */
    uint64_t tick_index;
} LnvG2dLoop;
```

#### `LnvG2dLoopResult`

```c
typedef struct LnvG2dLoopResult {
    uint32_t steps_executed;      /* 0..max_steps_per_frame */
    float    alpha;               /* interpolation factor in [0.0f, 1.0f) = accumulator / fixed_dt */
    int64_t  sim_time_ns;
    uint64_t tick_index;
    bool     clamped;             /* true if frame delta hit max_frame_dt_ns or max_steps_per_frame */
} LnvG2dLoopResult;
```

#### `LnvG2dStepFn`

```c
typedef void (*LnvG2dStepFn)(int64_t fixed_dt_ns, uint64_t tick_index, void *user);
```

#### `lnv_g2d_loop_init`

```c
LNV_API LnvResult lnv_g2d_loop_init(LnvG2dLoop *loop, const LnvG2dLoopDesc *desc);
```

Initialize a value-typed fixed-step simulation loop (zero heap allocation).

@thread any-thread
@ownership Writes into caller-owned `loop`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_g2d_loop_reset`

```c
LNV_API void lnv_g2d_loop_reset(LnvG2dLoop *loop, int64_t start_time_ns);
```

Reset loop accumulator, tick index, and anchor `last_time_ns = start_time_ns`.

@thread any-thread
@ownership Mutates caller-owned `loop`.
@return None.
@stability experimental

#### `lnv_g2d_loop_advance`

```c
LNV_API LnvResult lnv_g2d_loop_advance(LnvG2dLoop *loop, int64_t current_time_ns,
                                       LnvG2dStepFn step_fn, void *user,
                                       LnvG2dLoopResult *out_result);
```

Advance simulation up to `current_time_ns`, invoking `step_fn` (if non-NULL) for each fixed step.
First call anchors `last_time_ns = current_time_ns` with 0 steps; spiral-of-death clamps excess
delta and drops remaining accumulator beyond `max_steps_per_frame`.

@thread any-thread
@ownership Mutates `loop` and writes optional `out_result`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

### 2. Timestamp-preserving input & action mapping (RFC-0020 §4)

```c
#define LNV_G2D_MAX_ACTIONS             64u
#define LNV_G2D_MAX_BINDINGS_PER_ACTION 8u
#define LNV_G2D_MAX_EDGES_PER_FRAME     256u
```

#### `LnvG2dAction`

```c
typedef uint32_t LnvG2dAction; /* 0..LNV_G2D_MAX_ACTIONS-1 */
```

#### `LnvG2dBindingKind`

```c
typedef uint32_t LnvG2dBindingKind;
```

```c
#define LNV_G2D_BIND_NONE         0u
#define LNV_G2D_BIND_SCANCODE     1u /* USB HID scancode (LNV_SCANCODE_*), layout-independent */
#define LNV_G2D_BIND_MOUSE_BUTTON 2u /* LNV_BUTTON_* */
```

#### `LnvG2dBinding`

```c
typedef struct LnvG2dBinding {
    LnvG2dBindingKind kind;
    uint32_t          code;
} LnvG2dBinding;
```

#### `LnvG2dInputEdge`

```c
typedef struct LnvG2dInputEdge {
    int64_t  timestamp_ns; /* preserved OS monotonic timestamp (H-clock) */
    uint32_t scancode;     /* physical key/button code that triggered the edge */
    bool     pressed;      /* true = press edge, false = release edge */
    bool     is_repeat;    /* OS key auto-repeat */
    bool     synthetic;    /* true when generated on LNV_EVENT_WINDOW_FOCUS_LOST release */
} LnvG2dInputEdge;
```

#### `lnv_g2d_input_create`

```c
LNV_API LnvResult lnv_g2d_input_create(LnvContext *ctx, LnvG2dInput **out_input);
```

Create a timestamp-preserving input state & action mapper (steady-state zero heap allocation).

@thread owner-thread
@ownership Caller owns `*out_input`; release with lnv_g2d_input_destroy. `ctx` must outlive input.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_input_destroy`

```c
LNV_API void lnv_g2d_input_destroy(LnvG2dInput *input);
```

Destroy an input mapper. Accepts NULL.

@thread owner-thread
@ownership Consumes `input`.
@return None.
@stability experimental

#### `lnv_g2d_input_bind`

```c
LNV_API LnvResult lnv_g2d_input_bind(LnvG2dInput *input, LnvG2dAction action, LnvG2dBinding binding);
```

Add a physical scancode or mouse-button binding to `action` (up to 8 per action; duplicates ignored).

@thread owner-thread
@ownership Mutates `input`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED.
@stability experimental

#### `lnv_g2d_input_unbind_all`

```c
LNV_API LnvResult lnv_g2d_input_unbind_all(LnvG2dInput *input, LnvG2dAction action);
```

Remove all bindings for `action`.

@thread owner-thread
@ownership Mutates `input`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_g2d_input_set_raw_keyboard_active`

```c
LNV_API void lnv_g2d_input_set_raw_keyboard_active(LnvG2dInput *input, bool active);
```

Enable or disable ignoring LNV_EVENT_KEY_DOWN/UP inside lnv_g2d_input_push_event.
Set `active = true` when feeding keyboard edges from RFC-0018's raw input channel via
lnv_g2d_input_push_key_edge, preventing duplicate edges while still processing mouse/focus events.

@thread owner-thread
@ownership Mutates `input`.
@return None.
@stability experimental

#### `lnv_g2d_input_begin_frame`

```c
LNV_API void lnv_g2d_input_begin_frame(LnvG2dInput *input);
```

Begin a new frame: clears per-frame edge ring while preserving held physical key/button state.

@thread owner-thread
@ownership Mutates `input`.
@return None.
@stability experimental

#### `lnv_g2d_input_push_event`

```c
LNV_API void lnv_g2d_input_push_event(LnvG2dInput *input, const LnvEvent *ev);
```

Ingest a Core LnvEvent (keyboard, pointer move/down/up, and LNV_EVENT_WINDOW_FOCUS_LOST which
clears all held states and emits synthetic release edges for all pressed actions). Zero allocation.

@thread owner-thread
@ownership Borrows `ev`.
@return None.
@stability experimental

#### `lnv_g2d_input_push_key_edge`

```c
LNV_API void lnv_g2d_input_push_key_edge(LnvG2dInput *input, uint32_t scancode,
                                         bool pressed, bool is_repeat, int64_t timestamp_ns);
```

Ingest a raw physical keyboard edge directly with its OS monotonic timestamp. Zero allocation.

@thread owner-thread
@ownership Mutates `input`.
@return None.
@stability experimental

#### `lnv_g2d_input_action_down`

```c
LNV_API bool lnv_g2d_input_action_down(const LnvG2dInput *input, LnvG2dAction action);
```

Query whether any binding of `action` is currently held down.

@thread owner-thread
@ownership Borrows `input`.
@return true if held down.
@stability experimental

#### `lnv_g2d_input_action_pressed`

```c
LNV_API bool lnv_g2d_input_action_pressed(const LnvG2dInput *input, LnvG2dAction action,
                                          int64_t *out_timestamp_ns);
```

Query whether `action` had at least one non-repeat press edge this frame, optionally writing
the first such edge's OS monotonic timestamp to `out_timestamp_ns`.

@thread owner-thread
@ownership Borrows `input`.
@return true if pressed this frame.
@stability experimental

#### `lnv_g2d_input_action_released`

```c
LNV_API bool lnv_g2d_input_action_released(const LnvG2dInput *input, LnvG2dAction action,
                                           int64_t *out_timestamp_ns);
```

Query whether `action` had at least one release edge this frame, optionally writing the first
release edge's OS monotonic timestamp to `out_timestamp_ns`.

@thread owner-thread
@ownership Borrows `input`.
@return true if released this frame.
@stability experimental

#### `lnv_g2d_input_action_edges`

```c
LNV_API uint32_t lnv_g2d_input_action_edges(const LnvG2dInput *input, LnvG2dAction action,
                                            LnvG2dInputEdge *out_edges, uint32_t max_edges);
```

Copy all edges recorded for `action` this frame (in chronological order, up to `max_edges`) into
`out_edges` and return the total number of edges recorded for `action` this frame.

@thread owner-thread
@ownership Borrows `input` and writes into caller-owned `out_edges`.
@return Total edge count for `action` this frame.
@stability experimental

#### `lnv_g2d_input_pointer_pos`

```c
LNV_API LnvVec2 lnv_g2d_input_pointer_pos(const LnvG2dInput *input);
```

Return the last observed pointer position in window DIP coordinates.

@thread owner-thread
@ownership Borrows `input`.
@return Pointer position.
@stability experimental

### 3. Camera2D, World, Atlas, FrameAnim, Sprite Batching, Scene (RFC-0020 §5)

#### `LnvG2dCamera2D`

```c
typedef struct LnvG2dCamera2D {
    LnvVec2  position;         /* world coordinates at viewport center */
    float    zoom;             /* > 0.0f; 1.0f = 1 world unit == 1 DIP */
    float    rotation_rad;     /* clockwise radians (y-down, matching Render2D) */
    LnvRect  viewport;         /* destination viewport in canvas DIP */
    /* Deterministic trauma shake state */
    float    trauma;           /* [0.0f, 1.0f] */
    float    shake_max_offset; /* DIP at trauma == 1 */
    float    shake_max_angle;  /* radians at trauma == 1 */
    float    shake_decay;      /* trauma units per second */
    uint64_t shake_seed;
    double   shake_time_s;
    LnvVec2  shake_offset_;    /* computed by lnv_g2d_camera_step_shake */
    float    shake_angle_;
} LnvG2dCamera2D;
```

#### `lnv_g2d_camera_default`

```c
LNV_API LnvG2dCamera2D lnv_g2d_camera_default(LnvRect viewport);
```

Construct a default Camera2D centered at (0, 0) with zoom 1.0 over `viewport`.

@thread any-thread
@ownership Value return.
@return Initialized LnvG2dCamera2D.
@stability experimental

#### `lnv_g2d_camera_view_matrix`

```c
LNV_API LnvMat3 lnv_g2d_camera_view_matrix(const LnvG2dCamera2D *cam, float parallax_x, float parallax_y);
```

Compute the 2D view transform (world -> canvas DIP) with optional parallax factors.

@thread any-thread
@ownership Borrows `cam`.
@return 3x3 column-major affine matrix.
@stability experimental

#### `lnv_g2d_camera_world_to_screen`

```c
LNV_API LnvVec2 lnv_g2d_camera_world_to_screen(const LnvG2dCamera2D *cam, LnvVec2 world_pt);
```

Transform a world-space point into canvas/screen DIP coordinates (exact inverse of screen_to_world).

@thread any-thread
@ownership Borrows `cam`.
@return Screen-space DIP point.
@stability experimental

#### `lnv_g2d_camera_screen_to_world`

```c
LNV_API LnvVec2 lnv_g2d_camera_screen_to_world(const LnvG2dCamera2D *cam, LnvVec2 screen_pt);
```

Transform a canvas/screen DIP point into world coordinates (exact inverse of world_to_screen).

@thread any-thread
@ownership Borrows `cam`.
@return World-space point.
@stability experimental

#### `lnv_g2d_camera_visible_bounds`

```c
LNV_API LnvRect lnv_g2d_camera_visible_bounds(const LnvG2dCamera2D *cam, float parallax_x, float parallax_y);
```

Return the world-space axis-aligned bounding box enclosing all four corners of the rotated viewport.

@thread any-thread
@ownership Borrows `cam`.
@return World-space AABB for frustum culling.
@stability experimental

#### `lnv_g2d_camera_follow`

```c
LNV_API void lnv_g2d_camera_follow(LnvG2dCamera2D *cam, LnvVec2 target, float stiffness, float dt_s);
```

Exponentially damp `cam->position` toward `target` using frame-rate-independent `1 - exp(-stiffness * dt_s)`.

@thread any-thread
@ownership Mutates `cam`.
@return None.
@stability experimental

#### `lnv_g2d_camera_add_trauma`

```c
LNV_API void lnv_g2d_camera_add_trauma(LnvG2dCamera2D *cam, float amount);
```

Add `amount` to `cam->trauma`, clamped to [0.0f, 1.0f].

@thread any-thread
@ownership Mutates `cam`.
@return None.
@stability experimental

#### `lnv_g2d_camera_step_shake`

```c
LNV_API void lnv_g2d_camera_step_shake(LnvG2dCamera2D *cam, float dt_s);
```

Advance deterministic trauma shake by `dt_s` seconds and update `shake_offset_` / `shake_angle_`.

@thread any-thread
@ownership Mutates `cam`.
@return None.
@stability experimental

#### `lnv_g2d_camera_push`

```c
LNV_API void lnv_g2d_camera_push(LnvCanvas *canvas, const LnvG2dCamera2D *cam,
                                 float parallax_x, float parallax_y);
```

Clip `canvas` to `cam->viewport` and push `lnv_g2d_camera_view_matrix(cam, parallax_x, parallax_y)`.
Always pushes 2 canvas states (clip + transform); balance with two `lnv_canvas_pop(canvas)` calls.

@thread owner-thread
@ownership Borrows `canvas` and `cam`.
@return None.
@stability experimental

```c
#define LNV_G2D_SPRITE_FLIP_X     (1u << 0)
#define LNV_G2D_SPRITE_FLIP_Y     (1u << 1)
#define LNV_G2D_SPRITE_NINE_PATCH (1u << 2)
```

#### `LnvG2dSprite`

```c
typedef struct LnvG2dSprite {
    LnvRender2DImage  image;        /* borrowed Render2D image handle */
    LnvRect           src_px;       /* source region in image pixels ({0,0,0,0} = whole image) */
    LnvVec2           position;     /* world position of pivot */
    LnvVec2           size;         /* world size (DIP at zoom=1) */
    LnvVec2           pivot;        /* normalized [0..1] (0.5, 0.5 = center) */
    float             rotation_rad; /* clockwise radians */
    LnvColor8         tint;         /* sRGB straight alpha (white = unchanged) */
    LnvCanvasSampling sampling;
    uint32_t          flags;        /* LNV_G2D_SPRITE_* */
    int32_t           layer;        /* primary sort key (ascending) */
    uint32_t          sort_key;     /* secondary sort key (ascending; ties preserve input order) */
    LnvInsets         nine_src_px;  /* used iff LNV_G2D_SPRITE_NINE_PATCH */
    LnvInsets         nine_dst;
} LnvG2dSprite;
```

#### `LnvG2dAtlasRegion`

```c
typedef struct LnvG2dAtlasRegion {
    const char *name; /* optional, copied */
    LnvRect     rect_px;
} LnvG2dAtlasRegion;
```

#### `LnvG2dAnimFrame`

```c
typedef struct LnvG2dAnimFrame {
    LnvRect src_px;
    int64_t duration_ns; /* > 0 */
} LnvG2dAnimFrame;
```

#### `LnvG2dAnimPlayMode`

```c
typedef uint32_t LnvG2dAnimPlayMode;
```

```c
#define LNV_G2D_ANIM_ONCE      0u
#define LNV_G2D_ANIM_LOOP      1u
#define LNV_G2D_ANIM_PING_PONG 2u
```

#### `lnv_g2d_world_create`

```c
LNV_API LnvResult lnv_g2d_world_create(LnvContext *ctx, LnvRender2D *render2d, LnvG2dWorld **out_world);
```

Create a Game2D world owning generational pools for atlases, animations, tilemaps, emitters,
scenes, and reusable draw scratch buffers (bound to `render2d`'s owner thread).

@thread owner-thread
@ownership Caller owns `*out_world`; release with lnv_g2d_world_destroy. `ctx` and `render2d` must outlive world.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_world_destroy`

```c
LNV_API void lnv_g2d_world_destroy(LnvG2dWorld *world);
```

Destroy a Game2D world and all entities created within it. Accepts NULL.

@thread owner-thread
@ownership Consumes `world`.
@return None.
@stability experimental

#### `lnv_g2d_atlas_create`

```c
LNV_API LnvResult lnv_g2d_atlas_create(LnvG2dWorld *world, LnvRender2DImage image,
                                       const LnvG2dAtlasRegion *regions, uint32_t region_count,
                                       LnvG2dAtlas *out_atlas);
```

Create a sprite atlas with explicit named or indexed regions over `image`.

@thread owner-thread
@ownership Handle owned by `world`; release with lnv_g2d_atlas_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_LIMIT_EXCEEDED.
@stability experimental

#### `lnv_g2d_atlas_create_grid`

```c
LNV_API LnvResult lnv_g2d_atlas_create_grid(LnvG2dWorld *world, LnvRender2DImage image,
                                            uint32_t cell_w, uint32_t cell_h, uint32_t cols, uint32_t rows,
                                            LnvG2dAtlas *out_atlas);
```

Create a regular grid sprite atlas (`cols * rows` regions of `cell_w x cell_h` pixels).

@thread owner-thread
@ownership Handle owned by `world`; release with lnv_g2d_atlas_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_LIMIT_EXCEEDED.
@stability experimental

#### `lnv_g2d_atlas_destroy`

```c
LNV_API void lnv_g2d_atlas_destroy(LnvG2dWorld *world, LnvG2dAtlas atlas);
```

Destroy an atlas handle. Accepts null or stale handles.

@thread owner-thread
@ownership Releases handle in `world`.
@return None.
@stability experimental

#### `lnv_g2d_atlas_region`

```c
LNV_API LnvResult lnv_g2d_atlas_region(const LnvG2dWorld *world, LnvG2dAtlas atlas,
                                       uint32_t index, LnvRect *out_rect_px);
```

Retrieve region `index` in pixel coordinates.

@thread owner-thread
@ownership Borrows `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_atlas_find`

```c
LNV_API LnvResult lnv_g2d_atlas_find(const LnvG2dWorld *world, LnvG2dAtlas atlas,
                                     const char *name, LnvRect *out_rect_px);
```

Look up a named atlas region in pixel coordinates.

@thread owner-thread
@ownership Borrows `world` and `name`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_NOT_FOUND.
@stability experimental

#### `lnv_g2d_anim_create`

```c
LNV_API LnvResult lnv_g2d_anim_create(LnvG2dWorld *world, LnvRender2DImage image,
                                      const LnvG2dAnimFrame *frames, uint32_t frame_count,
                                      LnvG2dAnimPlayMode mode, LnvG2dAnim *out_anim);
```

Create a frame-based sprite animation asset.

@thread owner-thread
@ownership Handle owned by `world`; release with lnv_g2d_anim_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_LIMIT_EXCEEDED.
@stability experimental

#### `lnv_g2d_anim_destroy`

```c
LNV_API void lnv_g2d_anim_destroy(LnvG2dWorld *world, LnvG2dAnim anim);
```

Destroy a frame animation handle. Accepts null or stale handles.

@thread owner-thread
@ownership Releases handle in `world`.
@return None.
@stability experimental

#### `lnv_g2d_anim_sample`

```c
LNV_API LnvResult lnv_g2d_anim_sample(const LnvG2dWorld *world, LnvG2dAnim anim, int64_t elapsed_ns,
                                      LnvRender2DImage *out_image, LnvRect *out_src_px, bool *out_finished);
```

Sample a frame animation at `elapsed_ns` (clamped at 0 for negative values).

@thread owner-thread
@ownership Borrows `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_draw_sprites`

```c
LNV_API LnvResult lnv_g2d_draw_sprites(LnvG2dWorld *world, LnvCanvas *canvas,
                                       const LnvG2dCamera2D *cam,
                                       const LnvG2dSprite *sprites, uint32_t count);
```

Frustum-cull (when `cam != NULL`), stably sort by `(layer, sort_key)` using `world`'s reusable
scratch buffer (steady-state zero heap allocation), and submit all visible sprites to `canvas`.

@thread owner-thread
@ownership Borrows `world`, `canvas`, `cam`, and `sprites`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY (initial scratch growth only).
@stability experimental

### 4. TileMap (RFC-0020 §5.3)

```c
#define LNV_G2D_TILEMAP_MAX_LAYERS 16u
#define LNV_G2D_TILEMAP_MAX_CELLS  (4u * 1024u * 1024u) /* width * height <= 4,194,304 */
#define LNV_G2D_TILE_EMPTY         0u
#define LNV_G2D_TILE_FLIP_H        0x80000000u
#define LNV_G2D_TILE_FLIP_V        0x40000000u
#define LNV_G2D_TILE_ID_MASK       0x3FFFFFFFu /* 1-based tile index into tileset atlas (0 = empty) */
```

#### `LnvG2dTileMapDesc`

```c
typedef struct LnvG2dTileMapDesc {
    uint32_t    size;        /* = sizeof(LnvG2dTileMapDesc) */
    LnvG2dAtlas tileset;
    uint32_t    width;       /* tiles */
    uint32_t    height;      /* tiles */
    uint32_t    layer_count; /* 1..16 */
    float       tile_width;  /* world units (> 0) */
    float       tile_height; /* world units (> 0) */
    LnvVec2     origin;      /* world origin of tile (0,0) top-left */
} LnvG2dTileMapDesc;
```

#### `lnv_g2d_tile_map_desc_default`

```c
LNV_INLINE LnvG2dTileMapDesc lnv_g2d_tile_map_desc_default(void)
;
```

#### `lnv_g2d_tilemap_create`

```c
LNV_API LnvResult lnv_g2d_tilemap_create(LnvG2dWorld *world, const LnvG2dTileMapDesc *desc,
                                         LnvG2dTileMap *out_map);
```

Create a multi-layer tilemap bound to `desc->tileset`.

@thread owner-thread
@ownership Handle owned by `world`; release with lnv_g2d_tilemap_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_tilemap_destroy`

```c
LNV_API void lnv_g2d_tilemap_destroy(LnvG2dWorld *world, LnvG2dTileMap map);
```

Destroy a tilemap handle. Accepts null or stale handles.

@thread owner-thread
@ownership Releases handle in `world`.
@return None.
@stability experimental

#### `lnv_g2d_tilemap_set_tile`

```c
LNV_API LnvResult lnv_g2d_tilemap_set_tile(LnvG2dWorld *world, LnvG2dTileMap map,
                                           uint32_t layer, uint32_t x, uint32_t y, uint32_t tile);
```

Set a single cell in `layer` at `(x, y)` and mark that layer's draw cache dirty.

@thread owner-thread
@ownership Mutates tilemap inside `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_tilemap_set_layer_data`

```c
LNV_API LnvResult lnv_g2d_tilemap_set_layer_data(LnvG2dWorld *world, LnvG2dTileMap map,
                                                 uint32_t layer, const uint32_t *tiles, uint32_t count);
```

Replace all `width * height` cells in `layer` and mark that layer's draw cache dirty.

@thread owner-thread
@ownership Borrows `tiles`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_tilemap_draw`

```c
LNV_API LnvResult lnv_g2d_tilemap_draw(LnvG2dWorld *world, LnvCanvas *canvas,
                                       const LnvG2dCamera2D *cam, LnvG2dTileMap map,
                                       uint32_t layer_mask);
```

Draw selected tilemap layers (`layer_mask == 0` draws all layers) with O(1) visible cell range
culling when `cam != NULL`. Steady-state zero heap allocation when layers are clean.

@thread owner-thread
@ownership Borrows `world`, `canvas`, and `cam`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

### 5. CPU Particle Emitter & Parallax Scene (RFC-0020 §5.4)

```c
#define LNV_G2D_MAX_PARTICLES 65536u
```

#### `LnvG2dEmitterDesc`

```c
typedef struct LnvG2dEmitterDesc {
    uint32_t         size;          /* = sizeof(LnvG2dEmitterDesc) */
    uint32_t         max_particles; /* 1..65536, pre-allocated once (zero alloc in step/draw) */
    uint64_t         seed;          /* deterministic PRNG seed (0 -> fixed default seed) */
    LnvRender2DImage image;         /* {0} = draw solid circle via Render2D */
    LnvRect          src_px;
    LnvCanvasBlend   blend;         /* NORMAL or ADD */
    bool             world_space;
    float            rate_per_sec;  /* continuous emission rate */
    float            life_min_s, life_max_s;
    float            speed_min, speed_max;
    float            angle_rad, spread_rad;
    LnvVec2          gravity;
    float            drag;          /* [0..1] */
    float            size_start, size_end;
    float            spin_min_rad, spin_max_rad;
    LnvColor8        color_start, color_end;
} LnvG2dEmitterDesc;
```

#### `lnv_g2d_emitter_desc_default`

```c
LNV_INLINE LnvG2dEmitterDesc lnv_g2d_emitter_desc_default(void)
;
```

#### `lnv_g2d_emitter_create`

```c
LNV_API LnvResult lnv_g2d_emitter_create(LnvG2dWorld *world, const LnvG2dEmitterDesc *desc,
                                         LnvG2dEmitter *out_emitter);
```

Create a fixed-capacity CPU particle emitter with deterministic seeded PRNG. Every float
parameter must be finite.

@thread owner-thread
@ownership Handle owned by `world`; release with lnv_g2d_emitter_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_emitter_destroy`

```c
LNV_API void lnv_g2d_emitter_destroy(LnvG2dWorld *world, LnvG2dEmitter emitter);
```

Destroy an emitter handle. Accepts null or stale handles.

@thread owner-thread
@ownership Releases handle in `world`.
@return None.
@stability experimental

#### `lnv_g2d_emitter_set_position`

```c
LNV_API LnvResult lnv_g2d_emitter_set_position(LnvG2dWorld *world, LnvG2dEmitter emitter, LnvVec2 pos);
```

Update the emitter origin position.

@thread owner-thread
@ownership Mutates emitter in `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_emitter_set_emitting`

```c
LNV_API LnvResult lnv_g2d_emitter_set_emitting(LnvG2dWorld *world, LnvG2dEmitter emitter, bool emitting);
```

Enable or disable continuous emission.

@thread owner-thread
@ownership Mutates emitter in `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_emitter_burst`

```c
LNV_API LnvResult lnv_g2d_emitter_burst(LnvG2dWorld *world, LnvG2dEmitter emitter, uint32_t count);
```

Immediately spawn up to `count` particles (capped by remaining pool capacity). Zero allocation.

@thread owner-thread
@ownership Mutates emitter in `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_emitter_step`

```c
LNV_API LnvResult lnv_g2d_emitter_step(LnvG2dWorld *world, LnvG2dEmitter emitter, int64_t dt_ns);
```

Advance particle simulation by `dt_ns` nanoseconds. Zero heap allocation.

@thread owner-thread
@ownership Mutates emitter in `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_emitter_draw`

```c
LNV_API LnvResult lnv_g2d_emitter_draw(LnvG2dWorld *world, LnvCanvas *canvas,
                                       const LnvG2dCamera2D *cam, LnvG2dEmitter emitter);
```

Submit all visible alive particles to `canvas` via Render2D. Zero heap allocation.

@thread owner-thread
@ownership Borrows `world`, `canvas`, and `cam`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_emitter_alive_count`

```c
LNV_API uint32_t lnv_g2d_emitter_alive_count(const LnvG2dWorld *world, LnvG2dEmitter emitter);
```

Return the current number of alive particles (0 on invalid/stale handle).

@thread owner-thread
@ownership Borrows `world`.
@return Alive particle count.
@stability experimental

```c
#define LNV_G2D_MAX_SCENE_LAYERS 32u
```

#### `LnvG2dSceneLayerDesc`

```c
typedef struct LnvG2dSceneLayerDesc {
    float parallax_x; /* 1.0 = world locked; 0.0 = screen locked */
    float parallax_y;
    float opacity;    /* [0..1] */
    bool  visible;
} LnvG2dSceneLayerDesc;
```

#### `lnv_g2d_scene_create`

```c
LNV_API LnvResult lnv_g2d_scene_create(LnvG2dWorld *world, LnvG2dScene *out_scene);
```

Create a parallax scene container supporting up to 32 layers.

@thread owner-thread
@ownership Handle owned by `world`; release with lnv_g2d_scene_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_scene_destroy`

```c
LNV_API void lnv_g2d_scene_destroy(LnvG2dWorld *world, LnvG2dScene scene);
```

Destroy a scene handle. Accepts null or stale handles.

@thread owner-thread
@ownership Releases handle in `world`.
@return None.
@stability experimental

#### `lnv_g2d_scene_add_layer`

```c
LNV_API LnvResult lnv_g2d_scene_add_layer(LnvG2dWorld *world, LnvG2dScene scene,
                                          const LnvG2dSceneLayerDesc *desc, uint32_t *out_layer_index);
```

Append a parallax layer to `scene` (up to LNV_G2D_MAX_SCENE_LAYERS).

@thread owner-thread
@ownership Mutates scene in `world`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_LIMIT_EXCEEDED.
@stability experimental

#### `lnv_g2d_scene_layer_push`

```c
LNV_API LnvResult lnv_g2d_scene_layer_push(LnvG2dWorld *world, LnvG2dScene scene, uint32_t layer_index,
                                           LnvCanvas *canvas, const LnvG2dCamera2D *cam);
```

Push a scene layer's viewport clip, parallax view transform, and opacity onto `canvas`.
Always pushes 3 canvas states; balance with `lnv_g2d_scene_layer_pop(canvas)`.

@thread owner-thread
@ownership Borrows `world`, `canvas`, and `cam`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_scene_layer_pop`

```c
LNV_API void lnv_g2d_scene_layer_pop(LnvCanvas *canvas);
```

Pop the 3 canvas states pushed by `lnv_g2d_scene_layer_push`.

@thread owner-thread
@ownership Borrows `canvas`.
@return None.
@stability experimental

### 6. 2D Collision Shapes, SAT & Uniform Spatial Grid (RFC-0020 §6)

```c
#define LNV_G2D_MAX_POLY_VERTS 16u
```

#### `LnvG2dShapeKind`

```c
typedef uint32_t LnvG2dShapeKind;
```

```c
#define LNV_G2D_SHAPE_AABB        1u
#define LNV_G2D_SHAPE_CIRCLE      2u
#define LNV_G2D_SHAPE_CONVEX_POLY 3u
```

#### `LnvG2dTransform2D`

```c
typedef struct LnvG2dTransform2D {
    LnvVec2 position;
    float   rotation_rad; /* ignored for AABB (axis-aligned) */
} LnvG2dTransform2D;
```

#### `LnvG2dShape`

```c
typedef struct LnvG2dShape {
    LnvG2dShapeKind kind;
    union {
        struct { LnvVec2 half_extents; } aabb;                                  /* > 0 */
        struct { float radius; } circle;                                        /* > 0 */
        struct { LnvVec2 verts[LNV_G2D_MAX_POLY_VERTS]; uint32_t count; } poly; /* 3..16 strictly convex CCW */
    } u;
} LnvG2dShape;
```

#### `LnvG2dManifold`

```c
typedef struct LnvG2dManifold {
    bool    hit;
    LnvVec2 normal;  /* unit vector pointing from A to B (MTV = -normal * depth separates A from B) */
    float   depth;   /* >= 0.0f; 0.0f on exact tangent touch (hit == true) */
    LnvVec2 contact; /* representative contact point in world space */
} LnvG2dManifold;
```

#### `LnvG2dRayHit`

```c
typedef struct LnvG2dRayHit {
    bool     hit;
    float    t;       /* distance along normalized ray dir in [0, max_dist] */
    LnvVec2  point;
    LnvVec2  normal;
    uint64_t body_id; /* populated by spatial grid raycast */
} LnvG2dRayHit;
```

#### `lnv_g2d_shape_convex_poly`

```c
LNV_API LnvResult lnv_g2d_shape_convex_poly(const LnvVec2 *verts, uint32_t count, LnvG2dShape *out_shape);
```

Validate and construct a strictly convex CCW 2D polygon shape (3..16 vertices; rejects concave,
collinear, duplicate, non-finite, clockwise, or zero-area inputs).

@thread any-thread
@ownership Copies `verts` into caller-owned `out_shape`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_g2d_collide`

```c
LNV_API bool lnv_g2d_collide(const LnvG2dShape *a, LnvG2dTransform2D ta,
                             const LnvG2dShape *b, LnvG2dTransform2D tb,
                             LnvG2dManifold *out_manifold);
```

Narrow-phase collision test between any pair of AABB, Circle, and Convex Polygon shapes (SAT).
Tangent contact returns true with `depth == 0.0f`.

@thread any-thread
@ownership Borrows `a`, `b`, and writes optional `out_manifold`.
@return true if shapes overlap or touch tangentially.
@stability experimental

#### `lnv_g2d_point_in_shape`

```c
LNV_API bool lnv_g2d_point_in_shape(const LnvG2dShape *shape, LnvG2dTransform2D t, LnvVec2 pt);
```

Test whether world-space point `pt` lies inside or on the boundary of `shape` at transform `t`.

@thread any-thread
@ownership Borrows `shape`.
@return true if point is contained.
@stability experimental

#### `lnv_g2d_raycast_shape`

```c
LNV_API bool lnv_g2d_raycast_shape(const LnvG2dShape *shape, LnvG2dTransform2D t,
                                   LnvVec2 origin, LnvVec2 dir, float max_dist, LnvG2dRayHit *out_hit);
```

Cast a ray from `origin` along `dir` (normalized internally) up to `max_dist` against `shape`.

@thread any-thread
@ownership Borrows `shape` and writes optional `out_hit`.
@return true on intersection within [0, max_dist].
@stability experimental

#### `LnvG2dGridDesc`

```c
typedef struct LnvG2dGridDesc {
    uint32_t size;           /* = sizeof(LnvG2dGridDesc) */
    float    cell_size;      /* > 0.0f, finite, and 1 / cell_size finite */
    uint32_t initial_bodies; /* 0 = 256; at most 2^24 */
    uint32_t bucket_count;   /* power of two; 0 = 1024 */
} LnvG2dGridDesc;
```

#### `lnv_g2d_grid_desc_default`

```c
LNV_INLINE LnvG2dGridDesc lnv_g2d_grid_desc_default(void)
;
```

#### `lnv_g2d_grid_create`

```c
LNV_API LnvResult lnv_g2d_grid_create(LnvContext *ctx, const LnvG2dGridDesc *desc,
                                      LnvG2dSpatialGrid **out_grid);
```

Create a uniform spatial hash grid for 2D broad-phase queries (steady-state zero allocation).

@thread owner-thread (queries are read-only safe when not mutating)
@ownership Caller owns `*out_grid`; release with lnv_g2d_grid_destroy. `ctx` must outlive grid.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (initial_bodies above 2^24),
        or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_grid_destroy`

```c
LNV_API void lnv_g2d_grid_destroy(LnvG2dSpatialGrid *grid);
```

Destroy a spatial grid. Accepts NULL.

@thread owner-thread
@ownership Consumes `grid`.
@return None.
@stability experimental

#### `lnv_g2d_grid_upsert`

```c
LNV_API LnvResult lnv_g2d_grid_upsert(LnvG2dSpatialGrid *grid, uint64_t body_id, LnvRect world_aabb,
                                      uint32_t layer_mask);
```

Insert or update `body_id` with its world-space AABB and collision `layer_mask`. On failure an
existing body keeps its previous AABB, mask and cells.

@thread owner-thread
@ownership Mutates `grid`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (non-finite or negative-size AABB), LNV_ERR_LIMIT_EXCEEDED
        (the AABB spans more than 65536 cells, or the grid is full), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_grid_remove`

```c
LNV_API void lnv_g2d_grid_remove(LnvG2dSpatialGrid *grid, uint64_t body_id);
```

Remove `body_id` from `grid` (no-op if absent).

@thread owner-thread
@ownership Mutates `grid`.
@return None.
@stability experimental

#### `lnv_g2d_grid_clear`

```c
LNV_API void lnv_g2d_grid_clear(LnvG2dSpatialGrid *grid);
```

Remove all bodies from `grid` while keeping allocated capacity for steady-state zero allocation.

@thread owner-thread
@ownership Mutates `grid`.
@return None.
@stability experimental

#### `lnv_g2d_grid_query_aabb`

```c
LNV_API uint32_t lnv_g2d_grid_query_aabb(const LnvG2dSpatialGrid *grid, LnvRect aabb, uint32_t layer_mask,
                                         uint64_t *out_ids, uint32_t max_ids);
```

Query all unique bodies overlapping `aabb` whose `(body.layer_mask & layer_mask) != 0`
(or all layers when `layer_mask == 0`). Zero heap allocation. A non-finite or negative-size
`aabb` matches nothing.

@thread owner-thread (or concurrent read-only when grid is not mutated)
@ownership Borrows `grid` and writes up to `max_ids` into `out_ids`.
@return Total number of matching unique bodies.
@stability experimental

#### `lnv_g2d_grid_query_point`

```c
LNV_API uint32_t lnv_g2d_grid_query_point(const LnvG2dSpatialGrid *grid, LnvVec2 pt, uint32_t layer_mask,
                                          uint64_t *out_ids, uint32_t max_ids);
```

Query all unique bodies containing `pt`. Zero heap allocation.

@thread owner-thread
@ownership Borrows `grid` and writes up to `max_ids` into `out_ids`.
@return Total number of matching unique bodies.
@stability experimental

#### `lnv_g2d_grid_query_ray`

```c
LNV_API uint32_t lnv_g2d_grid_query_ray(const LnvG2dSpatialGrid *grid, LnvVec2 origin, LnvVec2 dir,
                                        float max_dist, uint32_t layer_mask,
                                        uint64_t *out_ids, uint32_t max_ids);
```

DDA grid traversal query returning all unique bodies whose AABBs intersect ray `(origin, dir, max_dist)`.
Zero heap allocation. Non-finite input or a negative `max_dist` matches nothing.

@thread owner-thread
@ownership Borrows `grid` and writes up to `max_ids` into `out_ids`.
@return Total number of matching unique bodies.
@stability experimental

### 7. Async Scene-Scoped Asset Manager (RFC-0020 §7.2)

#### `LnvG2dAssetKind`

```c
typedef uint32_t LnvG2dAssetKind;
```

```c
#define LNV_G2D_ASSET_RAW_BYTES 1u /* arbitrary byte blob */
#define LNV_G2D_ASSET_IMAGE     2u /* decoded RGBA8 -> LnvRender2DImage (requires LNV_HAS_IMAGE) */
```

#### `LnvG2dAssetState`

```c
typedef uint32_t LnvG2dAssetState;
```

```c
#define LNV_G2D_ASSET_LOADING 0u
#define LNV_G2D_ASSET_READY   1u
#define LNV_G2D_ASSET_FAILED  2u
```

#### `lnv_g2d_assets_create`

```c
LNV_API LnvResult lnv_g2d_assets_create(LnvContext *ctx, LnvRender2D *render2d, const LnvFileSystem *fs,
                                        LnvG2dAssets **out_assets);
```

Create an asynchronous scene-scoped asset loader backed by `fs` (NULL = native file system;
may be `lnv_pak_as_file_system(pak)`). Background I/O and CPU image decoding run on `ctx`'s
job executor; GPU uploads occur only on the owner thread inside `lnv_g2d_assets_poll`.

@thread owner-thread
@ownership Caller owns `*out_assets`; release with lnv_g2d_assets_destroy. `ctx`, `render2d`, and `fs` must outlive assets.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_assets_destroy`

```c
LNV_API void lnv_g2d_assets_destroy(LnvG2dAssets *assets);
```

Wait for in-flight background loads and destroy all loaded assets and Render2D images. Accepts NULL.

@thread owner-thread
@ownership Consumes `assets`.
@return None.
@stability experimental

#### `lnv_g2d_assets_load_async`

```c
LNV_API LnvResult lnv_g2d_assets_load_async(LnvG2dAssets *assets, const char *path,
                                            LnvG2dAssetKind kind, uint32_t scene_group,
                                            LnvG2dAsset *out_asset);
```

Queue or deduplicate an asynchronous load for `(path, kind)`, incrementing refcount and tagging
the asset with `scene_group` (`0` = global). One asset can be tagged with at most 16 distinct
non-zero scene groups at a time.

@thread owner-thread
@ownership Handle owned by `assets`; release each reference once, with lnv_g2d_assets_release or
           (for a non-zero `scene_group`) lnv_g2d_assets_unload_group, never both.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (IMAGE without LNV_HAS_IMAGE),
        LNV_ERR_LIMIT_EXCEEDED (the asset is already tagged with 16 other scene groups), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_assets_retain`

```c
LNV_API LnvResult lnv_g2d_assets_retain(LnvG2dAssets *assets, LnvG2dAsset asset);
```

Increment the reference count of an active asset handle.

@thread owner-thread
@ownership Mutates `assets`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE.
@stability experimental

#### `lnv_g2d_assets_release`

```c
LNV_API void lnv_g2d_assets_release(LnvG2dAssets *assets, LnvG2dAsset asset);
```

Decrement the reference count of `asset`, destroying its data/image once refcount reaches 0.
Global references (scene group 0 or lnv_g2d_assets_retain) are released first; once none is
left, the released reference is removed from a scene group so that lnv_g2d_assets_unload_group
does not release it again.

@thread owner-thread
@ownership Releases one reference in `assets`.
@return None.
@stability experimental

#### `lnv_g2d_assets_unload_group`

```c
LNV_API void lnv_g2d_assets_unload_group(LnvG2dAssets *assets, uint32_t scene_group);
```

Release all asset references belonging to `scene_group` (`scene_group != 0`), unloading any
asset whose refcount reaches 0.

@thread owner-thread
@ownership Releases group references in `assets`.
@return None.
@stability experimental

#### `lnv_g2d_assets_poll`

```c
LNV_API LnvResult lnv_g2d_assets_poll(LnvG2dAssets *assets, uint32_t max_uploads, uint32_t *out_completed);
```

Pump completed background jobs and upload up to `max_uploads` decoded CPU images into Render2D
(`0` = upload all ready images).

@thread owner-thread
@ownership Mutates `assets`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_g2d_assets_state`

```c
LNV_API LnvG2dAssetState lnv_g2d_assets_state(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                              LnvResult *out_error);
```

Query the current loading state of `asset` (and optionally its error code when FAILED).

@thread owner-thread
@ownership Borrows `assets`.
@return LNV_G2D_ASSET_LOADING, LNV_G2D_ASSET_READY, or LNV_G2D_ASSET_FAILED.
@stability experimental

#### `lnv_g2d_assets_get_image`

```c
LNV_API LnvResult lnv_g2d_assets_get_image(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                           LnvRender2DImage *out_image);
```

Retrieve the uploaded Render2D image handle for a READY `LNV_G2D_ASSET_IMAGE` asset.

@thread owner-thread
@ownership Borrowed handle valid while `asset` remains retained.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_PRECONDITION.
@stability experimental

#### `lnv_g2d_assets_get_bytes`

```c
LNV_API LnvResult lnv_g2d_assets_get_bytes(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                           const void **out_data, size_t *out_size);
```

Retrieve the raw byte buffer for a READY `LNV_G2D_ASSET_RAW_BYTES` asset.

@thread owner-thread
@ownership Borrowed pointer valid while `asset` remains retained.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_PRECONDITION.
@stability experimental

### 8. Optional 2D Polyphonic One-Shot SFX Pool (RFC-0020 §7.3, LNV_HAS_AUDIO)

#### `lnv_g2d_sfx_pool_create`

```c
LNV_API LnvResult lnv_g2d_sfx_pool_create(LnvContext *ctx, LnvAudioOutput *output, uint32_t max_voices,
                                          LnvG2dSfxPool **out_pool);
```

Create a polyphonic 2D one-shot SFX pool backed by `output` (`max_voices == 0` defaults to 16,
clamped to `[1, 64]`). Pre-allocates voice streams so `lnv_g2d_sfx_play` performs zero heap allocation.

@thread owner-thread
@ownership Caller owns `*out_pool`; release with lnv_g2d_sfx_pool_destroy. `ctx` and `output` must outlive pool.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_sfx_pool_destroy`

```c
LNV_API void lnv_g2d_sfx_pool_destroy(LnvG2dSfxPool *pool);
```

Destroy an SFX pool, stopping and releasing all voice streams and cached PCM buffers. Accepts NULL.

@thread owner-thread
@ownership Consumes `pool`.
@return None.
@stability experimental

#### `lnv_g2d_sfx_load_pcm`

```c
LNV_API LnvResult lnv_g2d_sfx_load_pcm(LnvG2dSfxPool *pool, const LnvAudioSpec *spec,
                                       const void *pcm, uint64_t frames, LnvG2dSfx *out_sfx);
```

Copy short interleaved PCM frames (F32 or S16, 1 or 2 channels) into `pool` for low-latency playback.
A clip must fit one voice's pre-allocated ring (at least 500 ms after resampling to the output rate),
because lnv_g2d_sfx_play writes it once; stream longer sounds with LnvAudioStream instead.

@thread owner-thread
@ownership Copies `pcm`; handle owned by `pool`, release with lnv_g2d_sfx_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED (the clip is
        longer than a voice's ring), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_g2d_sfx_destroy`

```c
LNV_API void lnv_g2d_sfx_destroy(LnvG2dSfxPool *pool, LnvG2dSfx sfx);
```

Destroy a loaded SFX handle. Accepts null or stale handles.

@thread owner-thread
@ownership Releases handle in `pool`.
@return None.
@stability experimental

#### `lnv_g2d_sfx_play`

```c
LNV_API LnvResult lnv_g2d_sfx_play(LnvG2dSfxPool *pool, LnvG2dSfx sfx, float gain, float pan);
```

Trigger a one-shot playback of `sfx` with linear `gain` (>= 0) and stereo `pan` in `[-1.0f, +1.0f]`.
Performs zero heap allocation during playback (reuses idle voice or steals oldest voice).

@thread owner-thread
@ownership Borrows `pool`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_BUSY.
@stability experimental
