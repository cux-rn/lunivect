# RFC-0007: Render2D 公共 API（图元、批处理、图集、裁剪、图层、路径、自定义着色器）

- 状态：Accepted（2026-12-05）
- 作者：Claude
- 审查者：负责人授权 Claude 决定技术方向（DECISIONS.md 2026-12-04）；非作者的技术复核由实现者 Neon 在 T2-R2D-01/02 中完成，发现问题走修订
- 关联任务 / ADR：T2-RFC-01 的 Render2D 部分（GPU 部分是 RFC-0005）；T2-R2D-01、T2-R2D-02、T2-R2D-03；Render2D 设计 `docs/rendering/02-renderer2d.md`；RFC-0001（设备丢失）、RFC-0005（纹理数组）；ADR-0003

## 动机

Render2D 是 GUI、Canvas 控件、Game2D 和多媒体可视化共用的 2D 渲染器（02-renderer2d 开头的约束：上层模块不得自带 GPU 渲染器）。T2-R2D-01/02 要开工，需要先定下 `include/lunivect/render2d.h`：
- 对象模型；
- 与 GPU 帧的关系；
- 坐标、颜色和像素对齐的语义；
- 图元、裁剪、图层、路径的函数签名；
- 错误模型；
- 资源（图集图片）的生命周期。

API 约定文档里的示例 B 只是 Phase 0 的草图，名字与后来定型的 GPU 接口不一致，以本 RFC 为准。

## 范围

| 部分 | 任务 | 本 RFC |
|---|---|---|
| 对象、帧、状态栈、基本图元、阴影、渐变、图片与九宫格、任意纹理、图集、统计 | T2-R2D-01 | 完整定义 |
| 路径裁剪与多层圆角裁剪（遮罩层）、图层、路径填充与描边、自定义着色器 | T2-R2D-02 | 完整定义 |
| 字形绘制 | T2-R2D-03 | 只定内部要求（§八）；公共函数的签名依赖 Text 的类型，在 RFC-0008（T2-RFC-02，Text）§八里定义 |

头文件按任务逐步加入：每个 PR 只声明它实现了的函数。这样不会出现"声明了但返回 `NOT_IMPLEMENTED`"的空壳函数。

## 详细设计

### 一、对象与帧

```c
/* lunivect/render2d.h — needs Lunivect::GPU. */

typedef struct LnvRender2D LnvRender2D;   /* system object, one per GPU device (or more) */
typedef struct LnvCanvas LnvCanvas;       /* recording interface between begin and end */

typedef struct LnvRender2DDesc {
    uint32_t size;                 /* = sizeof(LnvRender2DDesc) */
    uint32_t atlas_page_size;      /* 0 = 1024; power of two in 256..4096 */
    uint32_t atlas_layers;         /* layers per atlas texture array; 0 = 4 for A8, 2 for RGBA8 */
    uint32_t atlas_max_arrays;     /* texture arrays per atlas format (A8, RGBA8); 0 = 2; 1..2 */
    uint32_t gradient_cache_size;  /* distinct gradients per frame; 0 = 256 */
    uint32_t flags;                /* none yet; must be 0 */
} LnvRender2DDesc;

/**
 * Create a Render2D for `device`. Creates its pipelines, sampler and gradient ramp texture; the
 * atlas texture arrays are created on first use.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the device lacks texture arrays with
 *         the needed layers), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
 * @ownership Caller owns it; destroy with lnv_render2d_destroy before the device.
 * @thread owner thread of the device
 */
LNV_API LnvResult lnv_render2d_create(LnvGpuDevice *device, const LnvRender2DDesc *desc, LnvRender2D **out_render2d);
LNV_API void lnv_render2d_destroy(LnvRender2D *render2d);   /* accepts NULL; must not be inside begin/end */

typedef struct LnvRender2DTarget {
    uint32_t size;                 /* = sizeof(LnvRender2DTarget) */
    LnvGpuTexture texture;         /* RENDER_TARGET; RGBA8/BGRA8 (UNORM or _SRGB) or RGBA16_FLOAT */
    LnvGpuLoadOp load;             /* LOAD keeps the contents, CLEAR uses clear_color */
    LnvColor8 clear_color;         /* sRGB-encoded, straight alpha */
    float content_scale;           /* physical pixels per DIP; 0 = 1 */
    int64_t time_ns;               /* passed to custom shaders (LnvCustomInput::time); 0 is fine */
} LnvRender2DTarget;

/**
 * Start recording for `target`. Needs an open GPU frame (lnv_gpu_begin_frame). One canvas per
 * Render2D can be open at a time; several begin/end pairs per GPU frame are fine (several windows,
 * offscreen targets drawn first).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (no open GPU frame, or a canvas is
 *         already open), LNV_ERR_DEVICE_LOST.
 * @ownership *out_canvas belongs to the Render2D and is valid until lnv_render2d_end.
 * @thread owner thread
 */
LNV_API LnvResult lnv_render2d_begin(LnvRender2D *render2d, const LnvRender2DTarget *target, LnvCanvas **out_canvas);

/**
 * Finish recording: batch the canvas and record it as one render pass on the target, preceded by the
 * passes of its layers and masks. With `cmd` NULL, Render2D acquires a command buffer and submits
 * it; otherwise it records into `cmd` (outside a render pass), and the caller submits.
 * A canvas that recorded an error draws nothing.
 * @return LNV_OK; the canvas's recording error (see lnv_canvas_error); LNV_ERR_PRECONDITION (not
 *         this Render2D's open canvas, or pushes left on the state stack); LNV_ERR_OUT_OF_MEMORY;
 *         LNV_ERR_LIMIT_EXCEEDED (atlas or gradient cache full); LNV_ERR_DEVICE_LOST.
 * @thread owner thread
 */
LNV_API LnvResult lnv_render2d_end(LnvRender2D *render2d, LnvCanvas *canvas, LnvGpuCommandBuffer *cmd);

/** Size of the canvas in DIP (target size / content_scale) and its content scale. */
LNV_API LnvVec2 lnv_canvas_size(const LnvCanvas *canvas);
LNV_API float lnv_canvas_content_scale(const LnvCanvas *canvas);

/** First recording error of the canvas, or LNV_OK. Later calls after an error are ignored. */
LNV_API LnvResult lnv_canvas_error(const LnvCanvas *canvas);
```

**错误模型**（2026-12-27 起由 RFC-0029 §5.6.1 代替：只与一个命令有关的错误只少那一个命令，其余照画；下面是原来的约定）：
- 绘制和状态函数返回 `void`。参数错误（NaN、无穷大、越界、计数不符、未知枚举值）会被记成画布的第一个错误，信息写进 Context 的 last error；之后的调用全部忽略；`lnv_render2d_end` 返回这个错误，什么也不画。
- 宽或高 ≤ 0 的图形不画，也不算错误（与 CSS 一致）。

**与 GPU 帧的关系**：
- Render2D 不调用 `lnv_gpu_begin_frame`/`end_frame`，也不 present，这些由 App 或宿主负责。
- 实例数据用 `lnv_gpu_frame_alloc`；图集和渐变的上传用 `lnv_gpu_texture_update`。
- 嵌入模式下，Render2D 走的仍是公共 GPU 接口，所以 D3D11、Vulkan、Metal 的嵌入契约自动适用。

**线程**：Render2D 和画布都在 GPU 设备的属主线程上使用（08-threading，单线程渲染）。显示列表在 `end` 之前不可变，以后切换到渲染线程时只需改 `end` 的实现，API 不变（08 §2 的"帧包"）。

### 二、坐标、颜色、像素对齐

- **坐标**：DIP，原点左上，y 向下（06-core §5）。物理像素 = DIP × `content_scale`。
- **变换**：`LnvMat3`（Core，列主序 2D 仿射）。`push_transform(m)` 之后，当前变换 = 当前变换 × m。
- **颜色**：
  - API 一律用 `LnvColor8`：sRGB 编码，非预乘 alpha。Render2D 内部预乘。
  - 混合和渐变插值都在 **sRGB 编码空间**里做，与 CSS、主流设计工具和浏览器一致。
  - 目标是 `_SRGB` 格式或 `RGBA16_FLOAT` 时，由硬件或着色器转到线性再写入，混合在线性空间进行，观感与 UNORM 目标不同。App 和 UI 默认用 UNORM 目标。
- **抗锯齿**：SDF 图元用解析覆盖率（屏幕空间导数），路径用 1 物理像素的边缘带，图片用双线性。不用 MSAA。
- **像素对齐**（默认打开，可用 `push_snapping` 关闭）：
  - 当前变换没有旋转和斜切、缩放为正时：矩形、圆角矩形（填充和描边）、图片、九宫格、矩形裁剪和图层边界的边，都取整到最近的物理像素；这些图形的描边宽度取整到整数个物理像素（至少 1）。
  - 线段在轴对齐、且物理宽度为奇数时，中心线对齐到像素中心。
  - 椭圆、圆弧、路径、自定义着色器矩形和文字不做对齐（文字有自己的亚像素定位）。
  - 动画中缓慢移动的元素对齐后会一跳一跳，这时关闭对齐。

### 三、状态栈

```c
/* One stack for all state. Every push_* adds one entry; lnv_canvas_pop removes the latest, whatever
 * its kind. At most LNV_CANVAS_MAX_STACK_DEPTH entries; the stack must be empty at end. */
#define LNV_CANVAS_MAX_STACK_DEPTH 64u

LNV_API void lnv_canvas_push_transform(LnvCanvas *canvas, const LnvMat3 *transform);
LNV_API void lnv_canvas_push_clip_rect(LnvCanvas *canvas, LnvRect rect);
LNV_API void lnv_canvas_push_clip_rounded_rect(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii);
LNV_API void lnv_canvas_push_opacity(LnvCanvas *canvas, float opacity);     /* multiplies alpha per primitive */
LNV_API void lnv_canvas_push_blend(LnvCanvas *canvas, LnvCanvasBlend blend);
LNV_API void lnv_canvas_push_snapping(LnvCanvas *canvas, bool enabled);
/* T2-R2D-02 */
LNV_API void lnv_canvas_push_clip_path(LnvCanvas *canvas, const LnvPathData *path, LnvFillRule rule);
LNV_API void lnv_canvas_push_layer(LnvCanvas *canvas, const LnvCanvasLayer *layer);
LNV_API void lnv_canvas_pop(LnvCanvas *canvas);

typedef uint32_t LnvCanvasBlend;
#define LNV_CANVAS_BLEND_NORMAL 0u     /* source-over (premultiplied) */
#define LNV_CANVAS_BLEND_ADD 1u        /* src + dst */
#define LNV_CANVAS_BLEND_SCREEN 2u     /* src + dst * (1 - src) */
#define LNV_CANVAS_BLEND_MULTIPLY 3u   /* src * dst + dst * (1 - src.a); exact over opaque destinations */
```

**裁剪**：
- 当前变换下仍是轴对齐的矩形裁剪用剪刀矩形，代价几乎为零。旋转后的矩形和圆角矩形用着色器内的 SDF 裁剪，**同一时刻最多 1 层**解析裁剪，叠加在剪刀矩形之上。
- 再嵌套一层圆角裁剪，或者用路径裁剪：
  - T2-R2D-02 起：自动改用遮罩层，把遮罩渲染到 R8 离屏纹理，内容采样遮罩；
  - 在那之前：T2-R2D-01 把这种情况记为录制错误 `LNV_ERR_NOT_IMPLEMENTED`，并登记在 feature-matrix，R2D-02 实现后删掉这条登记。
- 裁剪按栈相交。

**不透明度**：`push_opacity` 只是把之后每个图元的 alpha 相乘，重叠处会看出接缝。要整组半透明（组不透明度），用 `push_layer`。

**混合**：每种混合模式是一条管线，切换会打断批次。`MULTIPLY` 用固定功能近似：在不透明目标上是精确的，在透明目标上会少 `src·(1−dst.a)` 一项。

### 四、图元

```c
typedef struct LnvCornerRadii { float top_left, top_right, bottom_right, bottom_left; } LnvCornerRadii;   /* DIP, circular corners */
LNV_INLINE LnvCornerRadii lnv_corner_radii(float r) { LnvCornerRadii c; c.top_left = c.top_right = c.bottom_right = c.bottom_left = r; return c; }

typedef uint32_t LnvPaintKind;
#define LNV_PAINT_SOLID 0u
#define LNV_PAINT_LINEAR_GRADIENT 1u
#define LNV_PAINT_RADIAL_GRADIENT 2u
#define LNV_PAINT_CONIC_GRADIENT 3u

typedef uint32_t LnvGradientSpread;
#define LNV_GRADIENT_PAD 0u
#define LNV_GRADIENT_REPEAT 1u
#define LNV_GRADIENT_REFLECT 2u

#define LNV_CANVAS_MAX_GRADIENT_STOPS 16u

typedef struct LnvGradientStop { float offset; LnvColor8 color; } LnvGradientStop;

typedef struct LnvPaint {
    LnvPaintKind kind;
    LnvColor8 color;                 /* SOLID */
    LnvVec2 p0;                      /* LINEAR: start; RADIAL, CONIC: center (DIP, current transform) */
    LnvVec2 p1;                      /* LINEAR: end */
    float radius;                    /* RADIAL */
    float angle;                     /* CONIC: angle of offset 0, radians, clockwise from +x (y down) */
    const LnvGradientStop *stops;    /* gradients: 2..LNV_CANVAS_MAX_GRADIENT_STOPS, offsets ascending in [0,1]; copied */
    uint32_t stop_count;
    LnvGradientSpread spread;
} LnvPaint;
LNV_INLINE LnvPaint lnv_paint_solid(LnvColor8 color);   /* zeroes the rest */

typedef uint32_t LnvStrokeAlign;   /* closed shapes: rects, rounded rects, ellipses */
#define LNV_STROKE_CENTER 0u
#define LNV_STROKE_INSIDE 1u        /* CSS borders */
#define LNV_STROKE_OUTSIDE 2u
typedef uint32_t LnvStrokeCap;     /* open shapes: lines, polylines, arcs, open paths */
#define LNV_STROKE_CAP_BUTT 0u
#define LNV_STROKE_CAP_ROUND 1u
#define LNV_STROKE_CAP_SQUARE 2u
typedef uint32_t LnvStrokeJoin;    /* polylines and paths */
#define LNV_STROKE_JOIN_ROUND 0u
#define LNV_STROKE_JOIN_MITER 1u
#define LNV_STROKE_JOIN_BEVEL 2u

typedef struct LnvStroke {
    float width;                     /* DIP, > 0 */
    LnvStrokeAlign align;
    LnvStrokeCap cap;
    LnvStrokeJoin join;
    float miter_limit;               /* 0 = 4 */
} LnvStroke;

LNV_API void lnv_canvas_fill_rect(LnvCanvas *canvas, LnvRect rect, const LnvPaint *paint);
LNV_API void lnv_canvas_fill_rounded_rect(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii, const LnvPaint *paint);
LNV_API void lnv_canvas_fill_ellipse(LnvCanvas *canvas, LnvRect bounds, const LnvPaint *paint);
LNV_API void lnv_canvas_stroke_rect(LnvCanvas *canvas, LnvRect rect, const LnvStroke *stroke, const LnvPaint *paint);
LNV_API void lnv_canvas_stroke_rounded_rect(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii,
                                            const LnvStroke *stroke, const LnvPaint *paint);
LNV_API void lnv_canvas_stroke_ellipse(LnvCanvas *canvas, LnvRect bounds, const LnvStroke *stroke, const LnvPaint *paint);
/* Angles in radians, clockwise from +x (y down); |sweep| >= 2*pi draws a full circle. */
LNV_API void lnv_canvas_stroke_arc(LnvCanvas *canvas, LnvVec2 center, float radius, float start_angle, float sweep_angle,
                                   const LnvStroke *stroke, const LnvPaint *paint);
LNV_API void lnv_canvas_stroke_line(LnvCanvas *canvas, LnvVec2 from, LnvVec2 to, const LnvStroke *stroke, const LnvPaint *paint);
#define LNV_CANVAS_MAX_POLYLINE_POINTS 1024u   /* longer: lnv_canvas_stroke_path */
LNV_API void lnv_canvas_stroke_polyline(LnvCanvas *canvas, const LnvVec2 *points, uint32_t count,
                                        const LnvStroke *stroke, const LnvPaint *paint);

typedef struct LnvBoxShadow {
    LnvVec2 offset;                  /* DIP */
    float blur;                      /* CSS blur radius in DIP (Gaussian sigma = blur / 2); 0 = hard edge */
    float spread;                    /* DIP; grows the shape, negative shrinks it */
    LnvColor8 color;
} LnvBoxShadow;
/* Outer shadow as in CSS box-shadow: not drawn inside `rect` (with its radii). */
LNV_API void lnv_canvas_draw_box_shadow(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii, const LnvBoxShadow *shadow);
```

**语义要点**：
- **圆角**：半径之和超过边长时按 CSS 规则等比缩小，负数视为 0。
- **描边**：
  - `align` 只对封闭图形起作用；开放图形一律居中。
  - 折线在 T2-R2D-01 里用胶囊 SDF 实现，接头总是圆的。T2-R2D-02 加入路径描边后，`join` 为 `MITER` 或 `BEVEL` 的折线改走路径描边。在那之前，这两种接头先按圆角画，并在 feature-matrix 登记。
  - 默认 `ROUND` 接头和 `BUTT` 线帽，这样零初始化的结构就能直接用。
- **渐变**：
  - 坐标与图形在同一个空间（当前变换下的 DIP）。在 sRGB 编码空间插值。
  - 色带缓存在一张 RGBA8 纹理里（每行 256 个纹素，按停止点和扩展方式的哈希复用）。一帧里不同的渐变超过 `gradient_cache_size` 时，记录错误 `LNV_ERR_LIMIT_EXCEEDED`（2026-12-27 起改为只用首尾两个颜色，双色渐变不占名额：RFC-0029 §5.6.2）。
  - 椭圆形的径向渐变用变换实现。
- **阴影**：用误差函数近似的解析模糊，`blur` 大时实例矩形按 3σ 外扩。内阴影（inset）不在 Phase 2。

### 五、图片、九宫格、任意纹理

```c
typedef struct LnvRender2DImage { uint64_t id; } LnvRender2DImage;   /* generational handle; 0 = none */

typedef uint32_t LnvRender2DImageFormat;
#define LNV_RENDER2D_IMAGE_RGBA8 0u    /* sRGB-encoded, straight alpha (what Lunivect::Image decodes to) */
#define LNV_RENDER2D_IMAGE_A8 1u       /* coverage mask, drawn in the tint color (icons, masks) */

#define LNV_RENDER2D_IMAGE_DEDICATED 0x1u   /* own texture instead of an atlas page */

typedef struct LnvRender2DImageDesc {
    uint32_t size;                   /* = sizeof(LnvRender2DImageDesc) */
    uint32_t width, height;          /* 1..LNV_GPU_TEXTURE_SIZE_LIMIT */
    LnvRender2DImageFormat format;
    const void *pixels;              /* optional (NULL = transparent); copied before returning */
    uint32_t row_pitch;              /* bytes; 0 = width * bytes per pixel */
    uint32_t flags;                  /* LNV_RENDER2D_IMAGE_* */
    const char *debug_name;          /* optional, copied */
} LnvRender2DImageDesc;

/**
 * Create an image. It goes into an atlas page when both sides are at most atlas_page_size / 2 and
 * DEDICATED is not set; otherwise it gets its own texture. The pixels are copied and uploaded at the
 * next lnv_render2d_begin, so this may be called outside GPU frames.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (atlas full: all arrays and layers
 *         in use), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
 * @ownership Destroy with lnv_render2d_image_destroy (frees the atlas space once the GPU is done).
 * @thread owner thread
 */
LNV_API LnvResult lnv_render2d_image_create(LnvRender2D *render2d, const LnvRender2DImageDesc *desc,
                                            LnvRender2DImage *out_image);
/** Replace a region (pixels); copied and uploaded at the next begin. */
LNV_API LnvResult lnv_render2d_image_update(LnvRender2D *render2d, LnvRender2DImage image, uint32_t x, uint32_t y,
                                            uint32_t width, uint32_t height, const void *pixels, uint32_t row_pitch);
LNV_API void lnv_render2d_image_destroy(LnvRender2D *render2d, LnvRender2DImage image);
/** Pixel size given at creation (2026-12-09 revision). STALE_HANDLE if `image` was destroyed. */
LNV_API LnvResult lnv_render2d_image_size(const LnvRender2D *render2d, LnvRender2DImage image,
                                          uint32_t *out_width, uint32_t *out_height);

typedef uint32_t LnvCanvasSampling;
#define LNV_CANVAS_SAMPLING_LINEAR 0u
#define LNV_CANVAS_SAMPLING_NEAREST 1u

/* src: pixels of the image (NULL = whole image); dst: DIP. tint multiplies RGBA8 images (white =
 * unchanged) and is the color of A8 images. */
LNV_API void lnv_canvas_draw_image(LnvCanvas *canvas, LnvRender2DImage image, const LnvRect *src, LnvRect dst,
                                   LnvColor8 tint, LnvCanvasSampling sampling);
/* Nine-patch: the corners keep their size (src_insets in pixels -> dst_insets in DIP), the edges
 * stretch along one axis, the center stretches. */
LNV_API void lnv_canvas_draw_nine_patch(LnvCanvas *canvas, LnvRender2DImage image, LnvInsets src_insets, LnvRect dst,
                                        LnvInsets dst_insets, LnvColor8 tint);
/* Any 2D SAMPLED texture of the device (render-to-texture results, video frames later). Its
 * contents are taken as encoded like the target (sRGB-encoded for UNORM targets). */
LNV_API void lnv_canvas_draw_texture(LnvCanvas *canvas, LnvGpuTexture texture, const LnvRect *src, LnvRect dst,
                                     LnvColor8 tint, LnvCanvasSampling sampling);
```

`LnvInsets`（`{ float left, top, right, bottom; }`）加进 Core 的 `lunivect/core/math.h`。它是通用几何类型，UI 的内边距也要用。

**图集**：
- **页**：`atlas_page_size` 见方，属于 2D 纹理数组的一层（RFC-0005）。两种格式（A8、RGBA8）各有最多 `atlas_max_arrays` 个数组，每个数组 `atlas_layers` 层，第一次用到时才创建，不能事后扩层（RHI 没有纹理之间的复制）。
- **默认显存**：A8 一个数组 4 MiB，RGBA8 一个数组 8 MiB；最多 2 + 2 个数组，合计 24 MiB。T2-BENCH-02 量过 B-MEM 之后再调。
- **打包**：每张图四周留 1 像素的边沿复制，避免双线性采样串色。打包算法由实现决定（skyline 或 shelf）。
- **一个批次的纹理绑定**：最多 4 个图集数组（A8 两个、RGBA8 两个）加 1 个普通纹理槽（独占图片、`draw_texture`、图层和遮罩的结果），与 02 §7 第 2 条一致。普通纹理槽换纹理会打断批次。
- **回收**：显式创建的图片不会被淘汰，销毁后它占的空间在 GPU 用完后回收。字形（§八）按页 LRU 淘汰。
- **mip**：Phase 2 的图片没有 mip，缩得很小时会有锯齿，留到 Phase 3。

**设备丢失**（RFC-0001）：Render2D 不保留图片的 CPU 副本。`begin` 发现 `lnv_gpu_device_generation` 变了时，会：
- 把图集页清成透明；
- 清空字形缓存和渐变缓存。

图片在所有者用 `lnv_render2d_image_update` 重新上传之前画成透明。图片的句柄始终有效。

### 六、图层（T2-R2D-02）

```c
#define LNV_CANVAS_MAX_LAYER_DEPTH 8u

typedef struct LnvCanvasLayer {
    uint32_t size;                   /* = sizeof(LnvCanvasLayer) */
    LnvRect bounds;                  /* DIP in the current transform; empty = the current clip bounds */
    float opacity;                   /* group opacity, 0..1 */
    LnvCanvasBlend blend;            /* how the layer is composited */
} LnvCanvasLayer;
```

- 图层内容渲染到一张离屏纹理：尺寸是边界的物理像素包围盒，按尺寸分桶从纹理池复用；已完成且连续 180 帧未使用的池中纹理在 `lnv_render2d_begin` 时释放，避免偶发大图层长期占用显存。`pop` 时按 `opacity` 和 `blend` 合成，合成受当时的裁剪约束。
- Phase 2 没有读取背景的效果，所以图层内容和父内容互不依赖。实现可以在主通道之前先渲染全部图层（深度优先），避免把父通道拆开。背景模糊（Phase 3）出现时再拆。**修订（2026-12-21，`RFC-0029` §4.2，PR #378）**：常规图层仍保持不读背景；仅显式调用背景滤镜、`draw_glass` 或需读目标混合模式时例外。**再次修订（2026-12-22，`T6-FX-05`）**：背景滤镜不切分通道，而是把背后的条目重画到一张小的离屏纹理；离屏通道按录制完成的先后执行，不再按深度（`RFC-0029` §4.2）。
- 模糊、颜色矩阵等效果在 Phase 3 加进 `LnvCanvasLayer`，靠 `size` 字段保持兼容。

### 七、路径与自定义着色器（T2-R2D-02）

路径数据的类型放在 Core（`lunivect/core/path.h`），不放在 `render2d.h`：Text 要用同样的类型输出字形轮廓（RFC-0008），以后的 SVG 解析也要用，而它们都不应该依赖 Render2D。

```c
/* lunivect/core/path.h */
typedef uint8_t LnvPathVerb;
#define LNV_PATH_MOVE_TO 0u    /* 1 point */
#define LNV_PATH_LINE_TO 1u    /* 1 point */
#define LNV_PATH_QUAD_TO 2u    /* 2 points: control, end */
#define LNV_PATH_CUBIC_TO 3u   /* 3 points: control 1, control 2, end */
#define LNV_PATH_CLOSE 4u      /* 0 points */

typedef struct LnvPathData {     /* borrowed for the call */
    const LnvPathVerb *verbs;
    uint32_t verb_count;
    const LnvVec2 *points;           /* in the user's coordinate space (for Render2D: DIP, current transform) */
    uint32_t point_count;            /* must equal the points the verbs consume */
} LnvPathData;

/** Check that point_count matches the verbs and every point is finite. @thread any */
LNV_API LnvResult lnv_path_validate(const LnvPathData *path);
```

```c
/* lunivect/render2d.h */
#define LNV_CANVAS_MAX_PATH_POINTS 65536u

typedef uint32_t LnvFillRule;
#define LNV_FILL_NONZERO 0u
#define LNV_FILL_EVEN_ODD 1u

LNV_API void lnv_canvas_fill_path(LnvCanvas *canvas, const LnvPathData *path, LnvFillRule rule, const LnvPaint *paint);
LNV_API void lnv_canvas_stroke_path(LnvCanvas *canvas, const LnvPathData *path, const LnvStroke *stroke, const LnvPaint *paint);
```

- **实现**：按当前缩放自适应展平（容差 0.25 物理像素），剪耳三角化（带孔多边形先桥接），加 1 物理像素的抗锯齿边缘带。描边先展开成多边形（`join`、`cap`、`miter_limit`），再走同样的填充。
- **自交多边形的已知限制**：剪耳不能精确实现自交轮廓上的 `NONZERO`/`EVEN_ODD` 语义。Phase 2 只保证三点：
  - 不崩溃，不越界；
  - 简单多边形和带孔多边形的结果正确；
  - 自交时结果确定（同样的输入，同样的输出）。

  精确的复杂填充（stencil-then-cover 或分块覆盖率）留到 Phase 3（02 §2），这条限制登记在 feature-matrix。
- **路径数据不可信**（以后会来自 SVG 文件）：`fuzz_path` 覆盖计数不符、NaN、退化曲线、超大坐标和超限点数。

```c
typedef struct LnvRender2DShader { uint64_t id; } LnvRender2DShader;

typedef struct LnvRender2DShaderDesc {
    uint32_t size;                         /* = sizeof(LnvRender2DShaderDesc) */
    const LnvGpuShaderDesc *fragment;      /* one per shader format (DXBC, SPIR-V, MSL); the device's is used */
    uint32_t fragment_count;
    uint32_t uniform_size;                 /* bytes, <= 256 */
    const char *debug_name;
} LnvRender2DShaderDesc;

LNV_API LnvResult lnv_render2d_shader_create(LnvRender2D *render2d, const LnvRender2DShaderDesc *desc,
                                             LnvRender2DShader *out_shader);
LNV_API void lnv_render2d_shader_destroy(LnvRender2D *render2d, LnvRender2DShader shader);
/* Fill `rect` with the shader. uniforms: uniform_size bytes, copied; textures may be zero handles. */
LNV_API void lnv_canvas_draw_custom(LnvCanvas *canvas, LnvRect rect, LnvRender2DShader shader, const void *uniforms,
                                    LnvGpuTexture texture0, LnvGpuTexture texture1);
```

**着色器契约**（02 §9）：
- 用户在 HLSL 里实现 `float4 lnv_custom(LnvCustomInput i)`，返回 sRGB 编码、预乘的颜色。
- `LnvCustomInput` 提供：局部 UV、矩形尺寸（DIP）、`time`（秒，取自目标的 `time_ns`）。
- 用户 uniform 在 `cbuffer LnvCustomUniforms : register(b1)`，两张纹理在 t0/t1，线性夹取采样器在 s0。
- `tools/shaderc` 增加 Render2D 自定义模式：把用户函数和 Render2D 的模板（`include/lunivect/shaders/render2d_custom.hlsli`）编译成三种格式，生成可以直接填进 `LnvRender2DShaderDesc` 的头文件。
- 模板负责裁剪（剪刀矩形和 SDF）、不透明度，以及按目标格式转换颜色编码。

### 八、字形（T2-R2D-03 的内部要求；公共函数见 RFC-0008 §八）

- **函数归属**：画文字的函数（画排版结果、画定位字形跑段）要用到 Text 的类型。Render2D 对 Text 只是可选依赖（04-modules 的虚线），所以这些函数放在只在两个模块都打开时才编译的头文件里（`lunivect/render2d_text.h`），签名由 RFC-0008 定。
- **内部要求**（02 §5）：
  - 缓存键：(字体面，字形 ID，像素尺寸 ×4 取整，亚像素 x 量化到 1/4 像素，渲染模式，合成粗体/斜体)；
  - 存放：灰度字形进 A8 页，彩色字形进 RGBA8 页；按页 LRU 淘汰；同一帧新增的字形批量上传；
  - 光栅化调用 Text 的 CPU 光栅化接口；
  - 大于 96 物理像素的字形改走路径；
  - 文本的伽马/对比度参数在 R2D-03 里按 ADR-0005 的决定实现。

### 九、统计

```c
typedef struct LnvRender2DStats {   /* the last lnv_render2d_end */
    uint32_t batches;
    uint32_t instances;
    uint32_t texture_binds;          /* bind group changes */
    uint32_t layers;                 /* incl. mask layers */
    uint32_t path_triangles;
    uint32_t gradients;
    uint64_t upload_bytes;           /* atlas + ramps + instances */
    uint32_t atlas_layers_used[2];   /* [0] A8, [1] RGBA8 */
    uint32_t glyph_cache_hits;       /* glyph draws found in the atlas (T2-R2D-03) */
    uint32_t glyph_cache_misses;     /* glyphs rasterized and uploaded in this frame */
    uint32_t glyph_paths;            /* glyph draws above 96 physical px, filled as paths */
} LnvRender2DStats;
LNV_API void lnv_render2d_stats(const LnvRender2D *render2d, LnvRender2DStats *out_stats);
```

最后三个字形字段随 R2D-03 加入（2026-12-07 修订）：
- 按每次画字形计数，同一帧里同一个字形画两次就算两次；
- `glyph_cache_misses` 包括被 LRU 淘汰后又重新光栅化的字形；
- 走路径的字形只算进 `glyph_paths`，不算命中或未命中。

统计结果给 Inspect 面板和基准报告用（02 §7 第 4 条）。

### 十、零分配与上限

- **稳态帧（同样的内容）零堆分配**，涉及的内存都在首次需要时分配，之后复用：
  - 显示列表、裁剪表、路径展平和三角化的临时数据：放在 Render2D 自己的帧 Arena 里，涨到峰值后不再增长；
  - 实例数据：`lnv_gpu_frame_alloc`；
  - 渐变色带、图层纹理池、图集打包器：都是固定容量或按需扩容一次。
- **数量上限**：

| 宏 | 值 | 超过时 |
|---|---|---|
| `LNV_CANVAS_MAX_STACK_DEPTH` | 64 | `LNV_ERR_LIMIT_EXCEEDED`（录制错误） |
| `LNV_CANVAS_MAX_LAYER_DEPTH` | 8 | 同上 |
| `LNV_CANVAS_MAX_GRADIENT_STOPS` | 16 | `LNV_ERR_INVALID_ARGUMENT` |
| `LNV_CANVAS_MAX_POLYLINE_POINTS` | 1024 | 同上（更长的用路径） |
| `LNV_CANVAS_MAX_PATH_POINTS` | 65536 | `LNV_ERR_LIMIT_EXCEEDED` |
| 自定义 uniform | 256 字节 | `LNV_ERR_INVALID_ARGUMENT`（创建时） |

## 兼容性

- **新模块**：`Lunivect::Render2D`，依赖 GPU 和 Core；`LNV_ENABLE_RENDER2D` 控制编译。合并发行版的 `render2d` 配置档加入它的源码（目前只有 Core + GPU）。
- **Core 新增**：`LnvInsets`（`core/math.h`）；`lunivect/core/path.h`（`LnvPathVerb`、`LnvPathData`、`lnv_path_validate`）。都是纯新增。
- **API 约定文档示例 B** 按本 RFC 改写。
- **稳定性**：本 RFC 的所有声明都标 `@stability experimental`。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 每种状态各有一个 pop（`pop_transform`、`pop_clip`…） | 多出 6 个函数，还会出现 push 和 pop 类型不配对的错误；统一的栈只有一种错误：结束时没出完栈 |
| 用 HTML Canvas 式的 `save`/`restore` 加"当前路径" | 当前路径要在画布里保存可变的构建状态，路径会被隐式复用；`LnvPathData` 借用调用方的数组，更直接，也方便零分配 |
| 绘制函数返回 `LnvResult` | 一帧有上万次调用，逐个检查返回值不现实；GPU 命令缓冲已经确立了"粘性错误 + 结束时报告"的模式 |
| 默认在线性空间混合 | 与 CSS、设计稿和其他 UI 框架的观感不一致（半透明叠加、渐变中段偏亮）；需要线性时用 `_SRGB` 目标 |
| 图片自动保留 CPU 副本，用于设备丢失后恢复 | 违背 07-memory 和 RFC-0001 的"内容由所有者重建、默认不保留大纹理副本"；UI 的图片缓存本来就保留了解码结果或 URI |
| 图片参数统一放进 `LnvPaint`（paint = 纯色、渐变或图片） | 图片还需要源矩形、采样方式和九宫格，塞进 paint 会让最常用的纯色调用变复杂 |
| `lnv_render2d_end` 总是自己提交 | 嵌入和多通道的宿主需要把 Render2D 的工作插在自己的命令之间；`cmd` 为 NULL 时仍然自动提交 |

## 测试计划

- **T2-R2D-01**：
  - Golden：每种图元 × DPI 1.0/1.25/1.5/2.0，在 WARP、lavapipe 和 Metal（macOS CI）上运行，三个后端的结果在 ±2/255、≤0.1% 以内一致；
  - 像素对齐专项：1.25、1.5 下 1 DIP 描边的矩形边缘没有半透明像素；
  - 批次数上限测试：固定场景下批次数不超过给定值；
  - 稳态帧零堆分配：用计数分配器；
  - 错误：NaN、超深的栈、结束时没出完栈、渐变停止点越界；
  - 图集：页满时返回 `LIMIT_EXCEEDED`、销毁后空间可以复用、设备丢失后图片画成透明，重新上传后恢复；
  - 基准：02 §11 第一行场景的 CPU 录制加批处理时间，写进基准报告（只记录数值，CI 不设阈值）。
- **T2-R2D-02**：
  - Golden：裁剪组合（剪刀矩形、1 层 SDF、嵌套圆角的遮罩、路径裁剪）、图层的透明度和混合；
  - 离屏结果与上屏结果逐像素一致；
  - 三角化的性质测试：面积守恒、没有翻转的三角形、自交输入不崩溃且结果确定；
  - `fuzz_path`；
  - 自定义着色器：三个后端各一个 Golden。
- **T2-R2D-03**：按 RFC-0008 和任务书。

## 未决问题

- **显示列表缓存**（02 §8，按子树复用命令）：Phase 3 再加 `LnvDisplayList`（录制一次、多次回放、只改变换和不透明度）。Phase 2 每帧重绘。
- **图片的 mip 和高质量缩小**：Phase 3。
- **内阴影、虚线、椭圆角**：等有控件需要时再加修订。
- **大图集的显存默认值**：T2-BENCH-02 测过 B-MEM 之后再调。

## 修订

- 2026-12-07：`LnvRender2DStats` 末尾加入三个字形统计字段（`glyph_cache_hits`、`glyph_cache_misses`、`glyph_paths`），在 T2-R2D-03 实现。起因是 Neon 在 R2D-03 开工前的提问。
- 2026-12-09：新增 `lnv_render2d_image_size`（属主线程，只读）。UI 的 `Image` 控件只拿到图片句柄，测量固有尺寸和按 `fit` 缩放都要知道像素宽高；UI 模块不能包含 Render2D 的内部头文件。Phase 2 里图片的固有尺寸按 1 像素 = 1 DIP 计算（同 CSS 的 `<img>`）；@2x 资源以后由控件属性声明。起因是 T2-UI-02 PR 3 开工前 Neon 的提问。
