# RFC-0055：色彩管理：广色域和 HDR 的窗口、图片、颜色值、视频

- 状态：Accepted（架构师授权，2026-12-29；同一天审定：控件内部不改、查找表的 ICC 不做、第 6 批移到大段二）
- 任务：`T6-RFC-04`（本文）、`T6-REF-01`（实现）
- 模块：`Lunivect::Core`（颜色换算）、`Lunivect::Gpu`（交换链的颜色空间）、`Lunivect::Render2D`（目标编码、宽颜色、色调映射、输出）、`Lunivect::Image`（读颜色说明并转换）、`Lunivect::Media`（HDR 元数据）、`Lunivect::Platform` 与 `Lunivect::App`（查屏幕、窗口开关）、`Lunivect::UI`（宽颜色的属性和主题令牌）
- 取代：`RFC-0029` OQ-5 的 #25；补完 `RFC-0004`（图片不做色彩管理）和 `RFC-0019` §2.5（PQ、HLG 只保留元数据）留下的部分

## 1. 做什么

| 例子 | 应用写什么 |
|---|---|
| 相机和手机拍的 Display P3 照片，在 P3 屏幕上和系统相册一样鲜艳，在普通屏幕上不发灰 | 窗口 `desc.color = lnv_window_color_auto()`，图片用 `lnv_image_color_wide()` 解码 |
| 只想让带 ICC 的图片颜色对，窗口还是普通的 | 图片用 `lnv_image_color_srgb()` 解码 |
| 播放 HDR10、HLG 视频：HDR 屏幕上高光真的亮，普通屏幕上不发灰、不过曝 | 视频部分什么都不写；窗口用 `auto` 就能亮 |
| 主题的强调色是 P3 里更艳的橙色 | 令牌写 `lnv_value_color_wide(lnv_color_p3(1.0f, 0.45f, 0.1f, 1.0f))` |
| 画布上比白还亮的高光（光标拖尾、粒子） | `lnv_paint_wide(lnv_color_light(color, 3.0f))` |
| 窗口拖到另一块屏幕、用户在系统设置里开关 HDR、调 SDR 亮度 | 什么都不写，框架跟着变 |

不用这些的程序：窗口仍是 8 位 sRGB，参考图逐像素不变，新代码靠链接裁掉（§13 写明剩下多少）。例外只有两处，都是修错：PQ、HLG 视频在普通窗口里会做色调映射（现在直接当 sRGB 显示，发灰），以及标明 BT.2020 原色的 SDR 视频会转到 sRGB。

## 2. 现状

- 画布的约定：颜色是 sRGB 编码、直通透明度的 `LnvColor8`，混合、渐变、滤镜都在编码后的值里算（`render2d.h` 第 10 行）。`_SRGB` 和 `RGBA16_FLOAT` 目标当成线性的，着色器先截断到 0..1 再转线性。
- 实例和路径顶点里的颜色已经是浮点，所以画布收到更宽的颜色时不用改顶点格式。渐变色带、滤镜中间纹理、图集是 8 位。
- 图片只解成 RGBA8，16 位取高字节，不看任何颜色说明（`image.h` 第 8 行）。
- 视频有 `LnvColorTransfer`（PQ、HLG 能认出来），没有原色和亮度信息，着色器不管传递函数。
- `LnvGpuCaps.hdr_output` 从没被设过；所有交换链都是默认颜色空间。
- `LnvColor`（`core/math.h`）是线性 RGBA 浮点，分量可以超过 1，`lnv_linear_to_oklab`、`lnv_oklab_to_linear` 不截断。**它就是本文的“宽颜色”，不另立类型。**

## 3. 总的做法

### 3.1 工作空间

工作空间叫**扩展 sRGB**：sRGB 的原色和白点，sRGB 的曲线，分量可以小于 0（比 sRGB 更艳）和大于 1（比白更亮），存在 `RGBA16_FLOAT` 里。曲线对负数取奇对称：

```
encode(x) = sign(x) * (|x| <= 0.0031308 ? 12.92 |x| : 1.055 |x|^(1/2.4) - 0.055)
decode(e) = sign(e) * (|e| <= 0.04045 ? |e| / 12.92 : ((|e| + 0.055) / 1.055)^2.4)
```

1.0 是“普通窗口的白”，系统的 SDR 白是多少尼特它就是多少。P3 的红在这个空间里是 (1.0931, −0.2267, −0.1501)，P3 的绿是 (−0.5116, 1.0183, −0.3107)；1000 尼特（白是 203 尼特时）是 1.995，10000 尼特是 5.296，半精度浮点都放得下，0.5 到 1 之间的一级是 1/2048，比 8 位细 8 倍。

为什么选它，不选线性空间：

- 混合、渐变、滤镜的公式和现在一样在编码后的值里算，**只含普通颜色的界面在宽窗口里和在普通窗口里算出同样的值**。选线性空间的话，半透明阴影、抗锯齿的字、渐变都会变样，每个控件都要重新调。
- 着色器已经有“编码后的值原样写出、不截断”这条路（普通 `UNORM` 目标走的就是它），写到浮点纹理里不用新的变体。
- 代价：高光的模糊和相加不符合光的物理，和现在一样；要物理正确的发光用已有的辉光滤镜（它本来就在线性空间算）。

### 3.2 从画布到屏幕

```
普通窗口：  画布 ──────────────────────────→ BGRA8 交换链                （现在的路，一个字都不改）
宽窗口：    画布 → RGBA16F 中间纹理（扩展 sRGB） → 输出一遍 → 交换链（按系统给的颜色空间）
```

输出这一遍做三件事：转到交换链的颜色空间；乘上“白在那里是多少”；把超过屏幕余量的亮度截住。为什么每个平台都要这一遍：Windows 的浮点交换链和 Apple 的 EDR 图层都只能是**线性**的（§11 的出处 1、4），而混合要在编码后的空间里做。

窗口被要求变宽、但屏幕是普通的 sRGB 屏时，走的就是普通窗口那条路，不多一个字节显存、不多一遍。

### 3.3 应用看得到的只有一个开关

`LnvWindowDesc.color`：`NULL`（默认，普通 sRGB）、`lnv_window_color_auto()`、`lnv_window_color_wide()`、`lnv_window_color_hdr()`。它们返回指向静态描述的指针，不是枚举：没有叫到这三个函数的程序不链接宽窗口的任何代码（和 `lnv_image_codec_webp()` 同一个做法）。

| 设置 | 屏幕是 sRGB | 屏幕是广色域 | 屏幕开着 HDR |
|---|---|---|---|
| `NULL` | 普通 | 普通 | 普通（系统自己把白调到用户设的亮度） |
| `wide` | 普通 | 广色域 | 广色域，不比白更亮 |
| `auto` | 普通 | 广色域 | 广色域；画面里有比白更亮的东西时打开余量，2 秒没有就关上 |
| `hdr` | 普通 | 广色域 | 一直开着余量 |

`auto` 和 `hdr` 的差别：手机和 Mac 打开余量会提高背光、耗电，系统还可能把别的内容压暗，所以没有高光时不该开。在 Windows 的 HDR 屏上两者没有差别（那里余量不用申请）。拿不准就用 `auto`：注释里这么写，指南的例子也一律用它。

## 4. 公共接口

所有新接口是 `@stability experimental`，注释在代码里按 `docs/api/01-c-api-conventions.md` §2.4 写全；这里只写声明和说明。

### 4.1 Core：颜色换算（`core/color_ops.h`）

```c
/** Colour of the Display P3 space, components with the sRGB curve, 0..1 (more: brighter than white), as linear sRGB. Components
 *  outside of 0..1 are the way colours that sRGB does not have are written. */
LNV_API LnvColor lnv_color_p3(float r, float g, float b, float a);

/** OKLCH as linear sRGB, not clamped. */
LNV_API LnvColor lnv_oklch_to_linear(LnvOklch lch);

/** `c` with `times` as much light; alpha stays. 1 = as it is, 2 = twice as bright as it (one photographic stop). */
LNV_INLINE LnvColor lnv_color_light(LnvColor c, float times);

/** The nearest colour that sRGB has: lightness and hue in OKLCH stay, chroma shrinks until what is cut off cannot be seen. Brighter than
 *  white: first as bright as white. A colour that fits is only rounded, as lnv_color_to_srgb8 does. */
LNV_API LnvColor8 lnv_color_fit_srgb8(LnvColor c);
```

- 不是有限数的分量当 0，`a` 夹到 0..1。`times` 小于 0 当 0。
- `lnv_color_fit_srgb8`：线性分量都在 [−0.0005, 1.0005] 里时直接取整。在 P3 里的最大分量大于 1（比白还亮）时先整体除以它；在 sRGB 里大于 1 不算：P3 的红在 sRGB 里是 1.22，却不比白亮。然后照 CSS Color 4 §13.2.2：OKLCH 里明度和色相不动，对彩度二分，截断后的颜色和它相差不到一个能看出来的差别（Oklab 里 0.02）就用截断后的。P3 的红变成 (255, 11, 11)，绿 (0, 251, 41)，蓝 (0, 0, 255)，橙 `P3(1, .45, .1)` 变成 (255, 113, 13)。只截断（`lnv_color_to_srgb8`）会让 P3 的橙偏黄；代价约 1 微秒，只在设颜色时算一次。
- 矩阵写成常数，测试从原色坐标再算一遍对照（P3 → sRGB 第一行 1.22494018、−0.22494018、0；BT.2020 → sRGB 第一行 1.66049100、−0.58764114、−0.07284986）。

### 4.2 Gpu：交换链的颜色空间（`gpu.h`）

```c
/** How the values of a swapchain are to be understood. @stability experimental */
typedef uint32_t LnvGpuColorSpace;
#define LNV_GPU_COLOR_SPACE_SRGB         0u /* default: sRGB, the way every swapchain was until now */
#define LNV_GPU_COLOR_SPACE_DISPLAY_P3   1u /* primaries of P3, curve of sRGB; BGRA8_UNORM or RGBA8_UNORM */
#define LNV_GPU_COLOR_SPACE_SCRGB_LINEAR 2u /* primaries of sRGB, linear, less than 0 and more than 1 allowed; RGBA16_FLOAT */

/* 接在 LnvGpuSwapchainDesc 末尾，用 LNV_DESC_HAS 读 */
    LnvGpuColorSpace color_space;       /* default LNV_GPU_COLOR_SPACE_SRGB */

/** The colour spaces that a swapchain on `surface` can have now: bit (1u << LNV_GPU_COLOR_SPACE_...). SRGB is always set. It can
 *  change when the window moves to another display. */
LNV_API uint32_t lnv_gpu_surface_color_spaces(LnvGpuDevice *device, const LnvNativeSurface *surface);

/** Change format and colour space outside of a frame; size, present mode and alpha mode stay. After an error the swapchain is as
 *  it was. */
LNV_API LnvResult lnv_gpu_swapchain_set_color_space(LnvGpuSwapchain *swapchain, LnvGpuFormat format, LnvGpuColorSpace color_space);
```

- `format` 是 0 时按颜色空间选：`SCRGB_LINEAR` 用 `RGBA16_FLOAT`，`DISPLAY_P3` 用表面喜欢的 8 位格式。格式和颜色空间配不上：`LNV_ERR_INVALID_ARGUMENT`；表面现在没有这个颜色空间：`LNV_ERR_UNSUPPORTED`；一帧里面：`LNV_ERR_PRECONDITION`；其余和 `lnv_gpu_swapchain_resize` 一样。
- `format = RGBA16_FLOAT` 而 `color_space = SRGB`：保持现在的行为（各后端的默认，D3D 上就是线性 scRGB）。
- `LnvGpuCaps.hdr_output` 从此有定义：这个设备在这个系统上**能**建 `SCRGB_LINEAR` 的交换链，而且大于 1 的值系统会处理。当前屏幕行不行问 `lnv_gpu_surface_color_spaces`。另加能力位 `LNV_GPU_FEAT_WIDE_SWAPCHAIN (1ULL << 14)`：至少有 `DISPLAY_P3` 或 `SCRGB_LINEAR` 之一。
- 不加 10 位 PQ 的交换链，理由在 §14。

### 4.3 Platform：窗口所在的屏幕（`platform.h`）

```c
typedef uint32_t LnvDisplayColor;
#define LNV_DISPLAY_COLOR_UNKNOWN 0u    /* the system does not say; treated as SRGB */
#define LNV_DISPLAY_COLOR_SRGB    1u    /* ... or a display whose own colours the system does not correct */
#define LNV_DISPLAY_COLOR_WIDE    2u    /* more colours than sRGB, and the system converts to them */
#define LNV_DISPLAY_COLOR_HDR     3u    /* also brighter than the white of ordinary windows */

typedef struct LnvWindowDisplayColor {
    uint32_t size;                  /* = sizeof(LnvWindowDisplayColor) */
    LnvDisplayColor kind;
    float white;                    /* what the white of ordinary windows is in LNV_GPU_COLOR_SPACE_SCRGB_LINEAR; > 0 */
    float white_nits;               /* how bright that is; 0 = the system does not say */
    float headroom;                 /* how many times as bright as white the display can be now; >= 1 */
    float max_headroom;             /* ... and at best, with headroom granted; >= headroom */
} LnvWindowDisplayColor;

LNV_INLINE LnvWindowDisplayColor lnv_window_display_color_init(void);   /* SRGB, 1, 0, 1, 1 */

/** What the display that shows most of `window` can do now. */
LNV_API LnvResult lnv_platform_window_display_color(LnvPlatform *platform, LnvPlatformWindow *window,
                                                    LnvWindowDisplayColor *out_color);

/** Ask for light above white, or give it back. Only some systems want to be asked; elsewhere this is LNV_OK and does nothing. */
LNV_API LnvResult lnv_platform_window_request_headroom(LnvPlatform *platform, LnvPlatformWindow *window, bool wanted);

/* 事件：上面任何一个值变了，或窗口到了另一块屏幕上。没有数据，收到以后再查 */
#define LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED  /* 编号取写代码时的下一个 */

/* 接在 LnvPlatformCapsEx 末尾 */
    bool window_display_color;        /* lnv_platform_window_display_color tells more than UNKNOWN */
```

### 4.4 App：开关和帧（`app.h`）

```c
/** How many colours, and how much light, a window may use. Static, never freed. */
typedef struct LnvWindowColor LnvWindowColor;
LNV_API const LnvWindowColor *lnv_window_color_auto(void);  /* what the display has; light above white while something needs it.
                                                             * If you are not sure, use this one. */
LNV_API const LnvWindowColor *lnv_window_color_wide(void);  /* more colours, nothing brighter than white */
LNV_API const LnvWindowColor *lnv_window_color_hdr(void);   /* more colours and light above white all the time */

/* 接在 LnvWindowDesc 末尾 */
    const LnvWindowColor *color;        /* default NULL: sRGB, as every window was until now */

/** Change it at any time; it takes effect with the next frame. NULL: back to sRGB. */
LNV_API LnvResult lnv_window_set_color(LnvWindow *window, const LnvWindowColor *color);

typedef struct LnvWindowColorState {
    uint32_t size;                  /* = sizeof(LnvWindowColorState) */
    LnvDisplayColor display;        /* what the display has */
    LnvDisplayColor active;         /* what the window uses: SRGB, WIDE or HDR */
    LnvGpuColorSpace color_space;   /* of its swapchain */
    float white_nits;               /* 0 = not known */
    float headroom;                 /* 1 unless `active` is HDR */
} LnvWindowColorState;
LNV_INLINE LnvWindowColorState lnv_window_color_state_init(void);
LNV_API LnvResult lnv_window_color_state(const LnvWindow *window, LnvWindowColorState *out_state);

/* 接在 LnvAppFrame 末尾（由 App 填，应用只读） */
    LnvGpuEncoding encoding;  /* pass it on in LnvRender2DTarget::encoding, LnvR3dTarget::encoding */
    float white_nits;              /* pass it on */
    float headroom;                /* pass it on */
```

- 做不到不是错误：窗口照样建，`lnv_window_color_state` 说实话。`desc.format` 不是 0 的窗口不能同时给 `color`（格式由框架定）：`LNV_ERR_INVALID_ARGUMENT`。
- 宽窗口的 `frame->target` 是中间纹理，`frame->format` 是 `RGBA16_FLOAT`；同一个窗口的格式在两帧之间会变（换屏幕、开关 HDR）。自己建管线的应用要按 `frame->format` 取管线，不能只在启动时建一次。只用画布和控件的应用不用管。
- `frame->encoding` 忘了传：画布把浮点目标当线性的，画面会明显偏暗，不会悄悄错一点。调试构建里能便宜地认出来就再记一条日志（第 2 批写的时候定，结果写在 §17）。

### 4.5 Render2D（`render2d.h`）

```c
/** How colours are stored in the target (gpu.h: Render2D, Render3D and App use it). @stability experimental */
typedef uint32_t LnvGpuEncoding;
#define LNV_GPU_ENCODING_FROM_FORMAT   0u /* default: _SRGB formats and RGBA16_FLOAT linear, the others sRGB-encoded */
#define LNV_GPU_ENCODING_EXTENDED_SRGB 1u /* RGBA16_FLOAT only: sRGB-encoded, less than 0 and more than 1 allowed */

/* 接在 LnvRender2DTarget 末尾，用 LNV_DESC_HAS 读 */
    LnvGpuEncoding encoding;
    float white_nits;              /* how bright 1.0 is, for HDR video; 0 = 203 (ITU-R BT.2408) */
    float headroom;                /* brightest value worth drawing, in times white, linear; 0 = 1. Only EXTENDED_SRGB has more than 1 */

/* LnvPaint 的种类里的一位。可以和 SOLID 及三种渐变合用 */
#define LNV_PAINT_WIDE 0x100u      /* the colours are LnvColor, see lnv_paint_wide and lnv_paint_wide_stops */

/** One colour that may lie outside of sRGB or be brighter than white. Where the target cannot show it, lnv_color_fit_srgb8 of it is
 *  drawn. */
LNV_API LnvPaint lnv_paint_wide(LnvColor color);

/** A stop with a wide colour. `stop.color` is what is drawn on targets that are not EXTENDED_SRGB. */
typedef struct LnvWideStop {
    LnvGradientStop stop;
    LnvColor color;
} LnvWideStop;
LNV_API LnvWideStop lnv_wide_stop(float offset, LnvColor color);      /* fills in stop.color with lnv_color_fit_srgb8 */

/** `gradient` (LINEAR, RADIAL or CONIC) with these stops instead of its own. */
LNV_INLINE LnvPaint lnv_paint_wide_stops(LnvPaint gradient, const LnvWideStop *stops, uint32_t stop_count);

/* 图片 */
#define LNV_RENDER2D_IMAGE_RGBA16F 2u      /* four half floats, EXTENDED_SRGB, straight alpha; always a texture of its own */
/** lnv_render2d_image_create for a RGBA16F picture that is brighter than white in places: `max_light` is its brightest pixel, in times
 *  white, linear, more than 1. lnv_canvas_draw_image maps it to the headroom of the target. */
LNV_API LnvResult lnv_render2d_image_create_hdr(LnvRender2D *render2d, const LnvRender2DImageDesc *desc, float max_light,
                                                LnvRender2DImage *out_image);

/* 输出的一遍。App 自己会做；嵌入画布、自己管交换链的程序用它 */
typedef struct LnvRender2DOutputDesc {
    uint32_t size;                 /* = sizeof(LnvRender2DOutputDesc) */
    LnvGpuTexture source;          /* RGBA16_FLOAT, EXTENDED_SRGB, premultiplied */
    LnvGpuTexture target;          /* as large as `source` */
    LnvGpuColorSpace color_space;  /* of `target` */
    float white;                   /* SCRGB_LINEAR: LnvWindowDisplayColor::white; 0 = 1 */
    float headroom;                /* values above this are drawn as this; 0 = 1 */
} LnvRender2DOutputDesc;
LNV_INLINE LnvRender2DOutputDesc lnv_render2d_output_desc_default(void);
LNV_API LnvResult lnv_render2d_output(LnvRender2D *render2d, LnvGpuCommandBuffer *cmd, const LnvRender2DOutputDesc *desc);
```

`LnvPaint` 是没有 `size` 的稳定结构，不能加字段，所以用现有的空位：

- `kind = LNV_PAINT_SOLID | LNV_PAINT_WIDE` 时，线性的 r、g、b、a 在 `p0.x`、`p0.y`、`p1.x`、`p1.y`，`color` 是 `lnv_color_fit_srgb8` 的结果。只看 `color` 的旧代码画出最接近的普通颜色。
- 渐变带 `LNV_PAINT_WIDE` 时，`stops` 指向 `LnvWideStop` 数组的第一个成员（C 允许指向第一个成员的指针转回整个结构）。旧代码认不得这个 `kind`，走原有的“未知种类”错误，不会按错误的步长读。
- 渐变的颜色在编码后的扩展 sRGB 里插值，和现在一样；`EXTENDED_SRGB` 目标的色带用第二张 256 宽的 `RGBA16_FLOAT` 纹理，第一次用到时才建。目标不是 `EXTENDED_SRGB` 时用 `stop.color` 走原来的 8 位色带。
- 比 `headroom` 还亮的颜色在画的时候整体乘小（按 P3 里的最大分量），色相不变；`Render2D` 另外记下乘小以前的亮度，`auto` 靠它知道要不要开余量（§5）。
- `lnv_paint_wide` 对每一个收 `LnvPaint`、`LnvCanvasPaint` 的函数有效，菱形渐变和 `LnvTextDrawDesc.fill`（宽颜色的文字）也行；图案不行，返回 `LNV_ERR_INVALID_ARGUMENT`。只收 `LnvColor8` 的参数（图片的 `tint`、阴影、滤镜的颜色）不变，见 §14。
- `encoding = EXTENDED_SRGB` 而纹理不是 `RGBA16_FLOAT`：`lnv_render2d_begin` 返回 `LNV_ERR_INVALID_ARGUMENT`。`headroom` 不是有限数或小于 1 当 1，大于 50 当 50。

3D 渲染：`LnvR3dTarget` 末尾加同名的 `LnvGpuEncoding encoding`。`EXTENDED_SRGB` 时色调映射的结果编码成扩展 sRGB 写出；结果仍在 0..1（色调映射的目标不变，见 §14）。纹理不是 `RGBA16_FLOAT` 时 `lnv_r3d_begin` 返回 `LNV_ERR_INVALID_ARGUMENT`。

### 4.6 UI（`ui.h`）

```c
#define LNV_VALUE_COLOR_WIDE 23u   /* LnvColor; accepted wherever LNV_VALUE_COLOR or LNV_VALUE_BRUSH is */
/* LnvValue.u 里加 */  struct { LnvColor color; LnvColor8 nearest; } wide;   /* `nearest`: what sRGB can show of `color` */
LNV_INLINE LnvValue lnv_value_color_wide(LnvColor color);
```

- `COLOR` 属性和主题令牌收 `COLOR_WIDE`，原样存、原样还给 `lnv_node_get` 和 `lnv_theme_token`。`BRUSH` 属性收到它时存成 `lnv_paint_wide`，和现在收到 `COLOR` 时一样。别的类型的属性不收。没有写过宽颜色的程序读不到这个类型。`lnv_value_color_wide` 顺手把最接近的 sRGB 颜色算好放在 `nearest` 里：要普通颜色的地方直接拿，界面库自己不带换算的代码。
- 过渡：一边宽一边普通时，普通的转成 `LnvColor`，和 `COLOR` 一样在预乘的 Oklab 里插值；“普通到普通”的过渡走原来的代码，一个像素都不变。
- 节点自己画的 `background`、`foreground`（包括 `Text` 的字）和边框用宽颜色画。`boxShadow` 不行：`LnvUiShadow.color` 是 `LnvColor8`（§14）。
- **控件内部不改**：通过 `lnv_w_theme_color_` 拿到的是 `lnv_color_fit_srgb8` 的结果，所以同一个强调色，控件内部画的部分（开关、滑块、进度条）是最接近的 sRGB。把 332 处一起改成宽颜色，换来的只是广色域屏上艳一点点，不值（§14）。对比度检查用的也是这个颜色，因为画出来的就是它。
- `ColorPicker`、`ColorWell` 仍然只编辑 sRGB（`RFC-0041` 第 944 行已经说明）；给它们一个宽颜色时显示最接近的普通颜色。
- 布局文件：颜色的写法加 `color(display-p3 1 0.45 0.1)`、`color(display-p3 1 0.45 0.1 / 0.5)`、`oklch(0.72 0.19 45)`，照 CSS Color 4 的语法，只收小写、只收数字（每个数的绝对值不超过 1000），不收百分号和 `none`。sRGB 放得下的编成普通的颜色；放不下的编成新的值类型，有这种值的 `.lnvlb` 写版本 2，旧的运行时按版本号拒绝，别的文件仍是版本 1、一个字节都不变。阴影和滤镜里写的用最接近的 sRGB 颜色；`bind` 的表达式只传得出 `#RRGGBBAA`，也是最接近的。`lnvl-ls` 的取色一起改。

### 4.7 Image（`image.h`、`image_provider.h`）

```c
/** What to do with the description of the colours in a file. Static, never freed. */
typedef struct LnvImageColorMode LnvImageColorMode;
LNV_API const LnvImageColorMode *lnv_image_color_srgb(void);   /* convert to sRGB; brighter than white is tone mapped */
LNV_API const LnvImageColorMode *lnv_image_color_wide(void);   /* keep all colours: extended sRGB in half floats where 8 bits do not do */

/* 接在 LnvImageDecodeDesc 末尾 */
    const LnvImageColorMode *color;       /* default NULL: the values of the file, to be treated as sRGB, as until now */

typedef uint32_t LnvImageColorSource;
#define LNV_IMAGE_COLOR_NONE    0u    /* the file says nothing: sRGB */
#define LNV_IMAGE_COLOR_SRGB    1u    /* PNG sRGB, or a profile that is sRGB */
#define LNV_IMAGE_COLOR_GAMMA   2u    /* PNG gAMA, cHRM */
#define LNV_IMAGE_COLOR_ICC     3u
#define LNV_IMAGE_COLOR_CICP    4u    /* PNG cICP, or the cicp tag of a profile */

typedef struct LnvImageColorInfo {
    uint32_t size;                    /* = sizeof(LnvImageColorInfo) */
    LnvImageColorSource source;
    bool ignored;                     /* there is a description, but it is broken, too large or of a kind that is not read: sRGB */
    bool convert;                     /* the values are not sRGB */
    bool wide;                        /* some colours of its space lie outside of sRGB */
    bool hdr;                         /* PQ or HLG */
    float max_nits;                   /* HDR: PNG cLLI, else mDCV, else 1000; otherwise 0 */
} LnvImageColorInfo;
LNV_INLINE LnvImageColorInfo lnv_image_color_info_init(void);
LNV_API LnvResult lnv_image_color_info(LnvContext *ctx, const void *data, size_t size, LnvImageColorInfo *out_info);

typedef uint32_t LnvImagePixels;
#define LNV_IMAGE_PIXELS_RGBA8   0u
#define LNV_IMAGE_PIXELS_RGBA16F 1u   /* four half floats, extended sRGB: LNV_RENDER2D_IMAGE_RGBA16F */

typedef struct LnvWideImage {
    uint32_t size;                    /* = sizeof(LnvWideImage) */
    uint32_t width, height, stride;   /* stride = width * 4 or width * 8 */
    LnvImageAlpha alpha;
    LnvImagePixels format;            /* RGBA16F only if the file has colours that need it, or 16 bits per channel */
    float max_light;                  /* more than 1: make the image with lnv_render2d_image_create_hdr */
    uint8_t *pixels;
    size_t pixels_size;
    const LnvAllocator *allocator;
} LnvWideImage;
LNV_INLINE LnvWideImage lnv_wide_image_init(void);
/** As lnv_image_decode with lnv_image_color_wide(), whatever `desc->color` says. */
LNV_API LnvResult lnv_image_decode_wide(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                                        LnvWideImage *out_image);
LNV_API void lnv_wide_image_free(LnvWideImage *image);

/* 接在 LnvImageProviderDesc 末尾 */
    const LnvImageColorMode *color;           /* default NULL */
```

- `lnv_image_decode`（输出 `LnvImage`，永远 RGBA8）收到 `lnv_image_color_wide()`：`LNV_ERR_INVALID_ARGUMENT`，文字里说用 `lnv_image_decode_wide`。
- 图片提供者用 `wide` 时，`LnvImageReadyView.reserved[0]` 改名 `format`（一个字节，值是 `LNV_IMAGE_PIXELS_*`；旧程序读到的一直是 0 = RGBA8），`reserved[1..2]` 不变；`max_light` 从新函数 `lnv_image_provider_max_light(provider, req_id)` 取，因为这个结构的断言不许有新字段。缓存按字节算预算，所以浮点图占两倍是如实计的；缓存键不含 `color`：每个提供者只有一种。
- 动图（APNG、WebP）：`LnvImageAnimationDesc.color`，打开时读一次说明，每帧照样转；GIF 没有颜色说明。只有 `lnv_image_color_srgb()`；`lnv_image_color_wide()` 返回 `LNV_ERR_INVALID_ARGUMENT`。

### 4.8 Media（`gpu.h`、`media.h`）

```c
typedef uint32_t LnvColorPrimaries;
#define LNV_COLOR_PRIMARIES_UNKNOWN 0u /* inferred: BT2020 with PQ or HLG, else BT709 */
#define LNV_COLOR_PRIMARIES_BT709   1u
#define LNV_COLOR_PRIMARIES_BT2020  2u
#define LNV_COLOR_PRIMARIES_P3_D65  3u

typedef struct LnvHdrMetadata {
    float mastering_max_nits;      /* SMPTE ST 2086; 0 = not known */
    float max_content_nits;        /* MaxCLL; 0 = not known */
} LnvHdrMetadata;

/* 接在 LnvGpuYuvFrame 末尾（它有 size） */
    LnvColorPrimaries primaries;
    LnvHdrMetadata    hdr;

/** Primaries and HDR metadata of a decoded frame; zeros where the file does not say. */
LNV_API LnvResult lnv_media_video_frame_hdr(const LnvMediaVideoFrame *frame, LnvColorPrimaries *out_primaries, LnvHdrMetadata *out_hdr);
```

`LnvMediaVideoFrameInfo`、`LnvYuvColorSpace` 没有 `size`，不能加字段，所以另加函数。`VideoView` 自己取、自己填，应用不用管。来源：MP4 的 `colr`（`nclx`）、`mdcv`、`clli` 盒；AV1 的元数据 OBU（dav1d 的 `content_light`、`mastering_display`）；Media Foundation 输出类型上的原色、传递函数、`MF_MT_MAX_LUMINANCE_LEVEL`、`MF_MT_MAX_MASTERING_LUMINANCE`（单位都是尼特，出处 14）。画面自己带的先算，没有的才看文件；盒的长度不对就当没有。没写矩阵的，PQ、HLG、BT.2020 按 BT.2020 猜，别的照旧按大小猜。Windows 上 10 位的片子解码成 `P010`，不再截成 8 位（系统不肯给时退回 `NV12`）。`LNV_YUV_LAYOUT_RGBA8` 的帧照原样画，不看颜色说明。

## 5. 窗口怎么跟着屏幕变

状态放在 `src/app/window_color.c`，只有 `lnv_window_color_*()` 指向它。每个窗口记：要什么、屏幕是什么、现在是什么、中间纹理。

1. **什么时候重新看**：窗口建好时；收到 `LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED`；`lnv_window_set_color`；GPU 设备重建后。只在帧开始之前换，一帧里不变。
2. **定计划**：设置和 `kind` 按 §3.3 的表得出 `SRGB`、`WIDE`、`HDR`；再和 `lnv_gpu_surface_color_spaces` 比。`WIDE` 先要 `DISPLAY_P3`（8 位，显存一半），没有再要 `SCRGB_LINEAR`；`HDR` 只要 `SCRGB_LINEAR`。都没有就是 `SRGB`。Windows 上 `WIDE` 也走 `SCRGB_LINEAR`（只有它）。
3. **换**：颜色空间或格式变了，叫 `lnv_gpu_swapchain_set_color_space`。不销毁交换链：微软说明重建会黑一下（出处 1）。失败就保持原样、记一条日志、这块屏幕不再试，直到下一次事件。
4. **只有白或余量变了**：不动交换链，只要一帧新的（`ON_DEMAND` 的窗口也要）。
5. **`auto` 的余量**：`Render2D` 记住这一帧里画过的最大亮度（HDR 视频、`max_light` 大于 1 的图片、最大分量大于 1 的宽颜色）。大于 1 时叫 `lnv_platform_window_request_headroom(true)` 并要下一帧；第一帧仍按余量 1 画，视频是色调映射过的，不会闪白。连续 2 秒没有就还回去；`ON_DEMAND` 的窗口用 App 的定时唤醒，不靠有没有帧。
6. 余量会慢慢变（Mac 和手机的亮度调节）：每一帧开始时问一次平台层的值，帧里只用这一个值。没有打开颜色开关的窗口不问。Android 有通知（`Display` 的监听），每次问用的是最后一次通知后的值，不用每帧过 JNI。iOS 没有通知，所以要了高光、又没有在画的窗口，由平台层定时看：余量刚动过的 2 秒里每 250 毫秒一次，之后每秒一次；不要高光就不看。苹果的系统会自己连续地调余量，变了 5 % 以上才发事件，不然停在一张 HDR 图片上的窗口会一直重画；没到 5 % 的攒着，攒够了照样发。
7. **和别的功能一起**：
   - 透明窗口和窗口材质：两种颜色空间都能预乘透明。HDR 屏上系统在线性空间里和桌面混合，半透明的边缘比普通窗口略亮，所有程序都一样。
   - 拖动大小：中间纹理和交换链同时换大小。
   - 设备丢失：交换链按 `SRGB` 重建，再走第 2 步。
   - `lnv_app` 的帧节奏、窗口外的拖动图片（8 位，画的是退回的颜色）不变。

## 6. 混合、渐变、滤镜在哪里算

| 项 | 普通窗口（现在） | 宽窗口 |
|---|---|---|
| 普通混合、抗锯齿、不透明度 | 编码后的 sRGB，8 位取整 | 编码后的扩展 sRGB，浮点。普通颜色得到同样的值，只差取整（1/255 以内） |
| 渐变 | 编码后的 sRGB；`LnvCanvasPaint` 有抖动 | 同样；目标不是 8 位，不抖动，抖动移到输出那一遍（8 位 P3 时） |
| 高斯模糊、背景模糊、阴影 | 预乘的编码值，中间纹理 8 位 | 同样的公式，中间纹理 `RGBA16_FLOAT`；大半径不再有色阶 |
| 辉光 | 目标存的值里，中间纹理浮点 | 同样，结果不截断：比白还亮的光可以叠加 |
| 颜色矩阵、噪点、卷积 | 结果截到 0..1 | 截到 0..1 和原来的值之间：原来在里面的不会被推出去，在外面的不会被推得更远 |
| 3D LUT（`.cube`）、HSL | 输入截到 0..1 | 先整体除以最大分量（大于 1 时），截到 0..1 去算，乘回；截掉的那一点负数按“结果的彩度 ÷ 输入的彩度”（最多 1）加回。什么都不改的滤镜不改 P3 和 HDR 的颜色，黑白的表也不会剩下颜色 |
| 混合模式 `MULTIPLY`、`OVERLAY` 等 | 两边截到 0..1 | 背景同上，盖上去的颜色截到 0..1。盖一层正片叠底不会把下面的 P3 照片变灰，盖黑色得到纯黑 |
| `ADD` | 靠格式截到 1 | 颜色不截；透明度在图层合成时截到 1，不然叠了两层的光会从底色里倒扣 |
| 滤镜读到的透明度 | 格式保证不超过 1 | 每次取样都截到 1（同上） |
| 描边滤镜认边缘 | 透明度 8 位取整后和阈值比 | 比之前按 8 位取整，两边认到同一条边 |
| 图片缩放、mipmap | 编码值里双线性 | 同样 |
| `legible` 的亮度 | 线性，sRGB | 线性；负的亮度当 0 |
| 自己写的滤镜（`RFC-0052`） | 收到、交回 0..1 的编码值 | 颜色可能小于 0、大于 1，透明度还是 0..1；指南和着色器前导里写明，不截断，应用自己决定 |

着色器用一个标志区分两种目标（`f_size.w`、`b_mode.z`，自己写的滤镜在前导里处理），1 是 `EXTENDED_SRGB`；普通目标是 0，走原来的算式，参考图一张不变。中间纹理的格式跟着目标。画布的主要着色器 `render2d.hlsl` 没有改：它写 `UNORM` 目标时本来就不截断。

## 7. 输出的一遍

盖满目标的一个矩形，着色器 `render2d_output.hlsl`，浮点和 8 位是同一个，由常量选；顶点着色器用滤镜的那个：

1. 取中间纹理；NaN 当 0（自己写的滤镜可能算出来）；
2. 除开预乘：除以 `k = clamp(max(r, g, b) / (1.1 · encode(headroom)), a, 1)`。平常 `k` 就是透明度；没有东西的地方有光（辉光、`ADD`）时比透明度大，不然一点点光除以很小的透明度会变成最亮的白。1.1 是因为 P3 的红编码后是 1.093；
3. `decode` 到线性；
4. `SCRGB_LINEAR`：在 BT.2020 里每个分量截到 `headroom`，乘 `white`，写出。负数保留；
5. `DISPLAY_P3`：乘 sRGB → P3 的矩阵，截到 0..1，编码，加 ±0.45 级的抖动，写出。`SRGB`：同样，没有矩阵也没有抖动，给自己管交换链、想在普通屏上也走这条路的程序；
6. 乘回 `k`，透明度照写。

过亮的画笔、视频、HDR 图片在画的时候已经按 `headroom` 整体缩小过（§4.5、§9），这里截的只是叠加出来的，和普通窗口在 1 处截断一样。不在 sRGB 里按 `max(r, g, b)` 整体缩：P3 的红会因此变暗。

已经是普通颜色、`white` 是 1 的像素，经过 3 和 5（或系统的反变换）回来，误差在 8 位的 1 级以内。

## 8. 图片的颜色

### 8.1 从文件里找说明（`src/image/image_color.c`）

不靠解码库，自己走一遍容器，只读需要的块。每一步都检查剩余长度。

| 格式 | 读什么 | 上限 |
|---|---|---|
| PNG、APNG | `IDAT` 之前的 `cICP`、`iCCP`、`sRGB`、`gAMA`、`cHRM`、`cLLI`、`mDCV` | 最多看 1024 个块；`iCCP` 用已有的 Wuffs zlib 解压，解到 4 MiB 为止 |
| JPEG | `SOS` 之前的 `APP2`，开头是 `ICC_PROFILE\0`、序号、总数 | 最多 255 段，合起来 4 MiB；缺段、重号、总数不一致就算坏 |
| WebP | `VP8X` 里的 `ICCP` 块 | 4 MiB |

PNG 里同时有几种时，按标准的优先级：`cICP`、`iCCP`、`sRGB`、`gAMA` 和 `cHRM`（出处 7，表 1）。

- `cICP`：`Matrix Coefficients` 必须是 0，`Full Range` 必须是 1（窄范围的当坏的）。原色收 1、9、12，传递函数收 1、6、13、14、15（sRGB 一类）、4（2.2）、8（线性）、16（PQ）、18（HLG）；别的当坏的。
- `gAMA` 单独出现、值在 45455 ± 50 里、没有 `cHRM`（或 `cHRM` 就是 sRGB 的）：当 sRGB，不转换。几乎所有老的截图都写着 45455，它们的本意就是 sRGB。`gAMA` 是 0、`cHRM` 的三角形面积是 0：当坏的。
- 坏的说明不让图片解码失败：落到下一种；一种能用的都没有才按 sRGB 显示，`ignored` 为真。浏览器也是这样；图片能看比颜色精确更要紧。

### 8.2 ICC（`src/image/icc.c`，按 ICC.1:2022）

收的配置文件：头 128 字节，第 36 字节起是 `acsp`，写的总长不大于手里的长度，设备类别是 `mntr`、`scnr`、`prtr`、`spac`，数据空间是 `RGB ` 或 `GRAY`，连接空间是 `XYZ ` 或 `Lab `。标签最多 100 个，每个的偏移和长度都要落在文件里，四字节对齐不强求。`CMYK` 和别的空间：`ignored`。

1. **有 `cicp` 标签**且上面的规则认得：用它。
2. **矩阵加曲线**：`rXYZ`、`gXYZ`、`bXYZ` 和 `rTRC`、`gTRC`、`bTRC`。曲线收 `curv`（0 个 = 直线，1 个 = u8Fixed8 的指数，2 到 4096 个 = 表，线性插值）和 `para`（0 到 4 号函数，s15Fixed16）。指数要在 0.1 到 10 之间；表不要求单调。
3. **灰度**：`kTRC`，白点就是连接空间的 D50，转出来是中性灰。只用在灰度的图片上；灰度的配置文件配了彩色的图片：`ignored`。
4. **只有查找表的**（`A2B0`、`A2B1`；类型 `mft1`、`mft2`、`mAB `）：不做，`ignored = true`，按 sRGB 显示。相机、手机、屏幕的配置文件几乎都是矩阵加曲线；只有查找表的主要是打印机和扫描仪，而解析它是最容易出安全漏洞的一段（§14）。同时有矩阵和查找表的用矩阵，结果和大多数程序一致。
5. 连接空间是 D50，用 Bradford 转到 D65 再到线性 sRGB。`chad` 标签不用管：连接空间里的数值已经转过了。矩阵的配置文件连接空间必须是 `XYZ `；灰度的可以是 `Lab `，这时 `kTRC` 给的是 L* / 100。矩阵写成四位小数，三行加起来差一点不是 1，把每行除以它的和，否则白页会变成 254。
6. **认出 sRGB**：到线性 sRGB 的矩阵和单位矩阵每项差不到 1/1024、17 个灰走每条曲线再编码差不到 1/512 时，当 sRGB，完全不转换：像素逐字节不变，也不花时间。常见的 `sRGB IEC61966-2.1`、`sRGB2014`、Facebook 的 `c2` 都落在这里。

内存：只借调用者的字节，另分配不超过 128 KB。没有递归。

### 8.3 转换

- 每个通道先查一张表（8 位 256 项，16 位的先算 4096 项再插值）得到线性值，乘 3 × 3，再编码。编码用 4096 项的表加插值，不逐像素叫 `powf`。
- `lnv_image_color_srgb()`：结果取整到 8 位。超出 sRGB 的按分量截断，不做 `lnv_color_fit_srgb8`：逐像素缩彩度太慢，而照片里截断看不出来，浏览器也是截断。
- `lnv_image_color_wide()`：文件的空间不超出 sRGB、又是 8 位时，结果和 `srgb` 一样是 RGBA8；否则是半精度浮点。16 位 PNG 从 Wuffs 取 16 位的行，不再丢低字节。
- 透明度不变；先转颜色再预乘。图片提供者对 8 位的图先按原来的编码值缩小、再转颜色，所以花的时间只和显示的大小有关；16 位的先整幅转成半精度浮点、再缩小，解码时的内存预算按两倍算。
- **HDR 图片**（PQ、HLG 的 PNG）：线性值除以 203 尼特，白就是普通窗口的白（出处 8）。`srgb` 时按 §9 映射到余量 1；`wide` 时原样留着，`max_light = max_nits / 203`，画的时候再映射。
- 画比目标余量更亮的图片时，`lnv_canvas_draw_image` 走视频的管线（它本来就能画单张 RGBA），在那里做同一个色调映射。这条路由 `lnv_render2d_image_create_hdr` 填在图片的表里，没有叫它的程序不链接那一段（`src/render2d/image_hdr.c`）；视频的着色器本来每个程序都带。浮点图画到只有 sRGB 的目标时先截到 0..1 再混合，和 `lnv_paint_wide` 退回普通颜色时一样。九宫格、图案、网格、粒子里的 HDR 图片不映射，只截，指南写明。

## 9. HDR 视频

`render2d_yuv.hlsl` 在矩阵之后按 `LnvColorTransfer` 走（SDR 的路不变）：

1. **PQ**：截到 0..1，ST 2084 的 EOTF 得到尼特。**HLG**：反 OETF 得到场景光，OOTF 用 1000 尼特的 γ = 1.2，也得到尼特（BT.2100）。
2. **内容的峰值** `P`：HLG 1000；PQ 用 MaxCLL，没有用母版屏的最大亮度，再没有用 1000；夹到 203 到 10000。
3. **屏幕的峰值** `T = headroom × white_nits`（`white_nits` 是 0 时用 203）。
4. `P > T` 时做 BT.2390 的 EETF（出处 9，§5.4.1，`KS = 1.5 maxLum − 0.5`，黑位不动），作用在 `M = max(R, G, B)` 上，三个分量一起乘 `M2 / M`。这是 BT.2408-9 附录 5 的第 5 种方法 maxRGB：不产生超出色域的颜色，色度不变（出处 8）。`P <= T` 时不动。
5. 除以 `white_nits`（0 时 203），BT.2020 转 sRGB 原色，编码。
6. 目标是普通的：转完以后有负分量的，往自己的亮度 `Y` 靠，刚好到 0 为止，再截上面。目标是 `EXTENDED_SRGB` 的：负数留着。

数值（测试用这张表，单位尼特）：

| 内容峰值 → 屏幕峰值 | 开始压的地方 | 100 | 203 | 400 | 1000 |
|---|---|---|---|---|---|
| 1000 → 203（普通窗口） | 87.8 | 99.4 | 159.0 | 193.6 | 203.0 |
| 4000 → 203 | 40.2 | 85.9 | 127.9 | 163.8 | 193.7 |
| 1000 → 406（余量 2） | 256.7 | 100 | 203 | 352.3 | 406.0 |
| 1000 → 600 | 464.0 | 100 | 203 | 400 | 600.0 |

“直出”在各系统的意思不同，跟着系统自带的播放器：Windows 告诉我们白是多少尼特，所以视频的 1000 尼特就是 1000 尼特，和界面的白多亮无关；Apple 和 Android 不说，按 203 尼特等于白来放，屏幕调暗时视频一起暗。

SDR 视频在宽窗口里和现在一样当 sRGB 编码值画，白就是界面的白。

## 10. 每个后端能做到什么

“能”表示照官方文档这样做。做好的：Windows 的三个后端，和 Metal（2026-12-31，在 iPad Pro M4 真机和 iOS 模拟器里跑过；macOS 只在 CI 的虚拟机里跑过，那里的屏幕没有 HDR），Android 的两个后端（2026-12-31，一台 Android 13 平板的 GLES3，一台 Android 16 手机的 Vulkan 和 GLES3），以及 Linux Wayland（2027-01-02，Vulkan 走 `lnv_gpu_surface_color_spaces`，屏幕信息从 SDL3 属性和事件来；GitHub CI 的 Mesa 与 weston 均无 `color-management-v1`，**未在真实 `color-management-v1` 合成器上实测**；X11 与 GLX 只报 `SRGB`）。

| 后端 | 广色域 | HDR | 怎么做 | 做不到时 |
|---|---|---|---|---|
| D3D11、D3D12（Windows 10 1709+） | HDR 屏能；SDR 屏要 Windows 11 22H2+ 开着自动色彩管理 | 能 | `R16G16B16A16_FLOAT`，`SetColorSpace1(RGB_FULL_G10_NONE_P709)`；1.0 在 HDR 屏上是 80 尼特，在 SDR 广色域屏上是屏幕的白 | 没有自动色彩管理的广色域屏：系统不转换，报 `SRGB`（现在的样子，颜色偏艳，所有不管色彩的程序都这样） |
| Vulkan（Windows） | 同上，驱动列出时 | 同上，驱动列出时 | `VK_EXT_swapchain_colorspace`，`EXTENDED_SRGB_LINEAR` + `R16G16B16A16_SFLOAT` | 表面不列出就没有那一位 |
| Vulkan（Linux Wayland） | 合成器有 `color-management-v1` 而且 Mesa 列出时 | 同左 | 同上；屏幕信息从 SDL3 的属性来 | X11：没有 |
| Vulkan（Android 8+） | 能（`DISPLAY_P3_NONLINEAR`），`Display.isWideColorGamut()` 为真时 | Android 15+，驱动列出 `EXTENDED_SRGB_LINEAR` 时 | 余量：`SurfaceView.setDesiredHdrHeadroom()` 和 `Display.getHdrSdrRatio()`，走 JNI（§10.3） | 低于 15 只报广色域：14 说余量，但没有给 `SurfaceView` 要高光的接口 |
| Metal（macOS 10.15+、iOS 16+） | 能（`BGRA8Unorm`，`kCGColorSpaceDisplayP3`） | 能 | `RGBA16Float`，`kCGColorSpaceExtendedLinearSRGB`，`wantsExtendedDynamicRangeContent = YES`；1.0 是 SDR 白，超过余量的由系统截。普通窗口的图层写明是 sRGB（KI-2274：不写的话，系统把数值直接给屏幕，P3 屏上每个颜色都偏艳） | iOS 16 以前不报 HDR；模拟器有 P3，没有余量 |
| GLES3 EGL（Android） | 能，有 `EGL_EXT_gl_colorspace_display_p3_passthrough` 时 | 不能 | 编码由我们做，所以要 `passthrough` 那个扩展；颜色空间只能在建表面时给，换的时候重建 EGL 表面；一个窗口同时只能有一个表面，所以先拆旧的，新的建不成就照旧的样子重建 | 没有扩展就没有；HDR 请用 Vulkan |
| GL 3.3（WGL、GLX） | 不能 | 不能 | — | `lnv_gpu_surface_color_spaces` 只有 `SRGB` |
| 没有窗口（`host`、离屏） | 画布的 `EXTENDED_SRGB` 目标能用 | 同左 | 离屏纹理，测试和截图用 | — |

半精度浮点做渲染目标：GLES3 要 `EXT_color_buffer_half_float` 或 `EXT_color_buffer_float`，没有时不报广色域。

### 10.1 Windows 怎么查屏幕（`src/platform/window_color_win32.c`）

系统调用放在一张函数表里，测试换掉它，和 `window_material_win32.h` 一样。

1. `MonitorFromWindow(NEAREST)` → 设备名 → `QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS)` 里同名的那条路径。
2. `DisplayConfigGetDeviceInfo` 类型 15（`GET_ADVANCED_COLOR_INFO_2`，SDK 26100 的头文件里有）的 `activeColorMode`：`SDR`、`WCG`、`HDR`。旧系统不认时用类型 9：`advancedColorEnabled` 且不 `wideColorEnforced` 是 HDR，两个都有是 WCG。DXGI 不行：微软写明 `IDXGIOutput6` 分不出 SDR 的广色域屏（出处 1）。
3. HDR 时：类型 11 的 `SDRWhiteLevel / 1000` 就是 `white`（1000 表示 80 尼特，出处 3），`white_nits = white × 80`；`headroom = MaxLuminance / white_nits`，`MaxLuminance` 从 `DXGI_OUTPUT_DESC1` 来，是 0 时当 `white_nits`。WCG 时 `white = 1`、`white_nits = 0`、`headroom = 1`。
4. 什么时候再查：`WM_DISPLAYCHANGE`、`WM_SETTINGCHANGE`、窗口换了显示器、窗口被激活；窗口在 HDR 屏上不断出帧时每秒最多一次。值变了才发事件。
5. 已知的限制：窗口不出帧、也没被激活时，用户拖系统设置里的 SDR 亮度滑块，窗口要到下一次激活才跟上。为此每秒醒一次不值得。

### 10.2 其他系统

- macOS：`NSScreen` 的 `maximumExtendedDynamicRangeColorComponentValue`（现在的）和 `maximumPotentialExtendedDynamicRangeColorComponentValue`（最多）、`canRepresentDisplayGamut:NSDisplayGamutP3`；`NSApplicationDidChangeScreenParametersNotification` 和换屏幕时重查，余量每帧问一次。没有内容要高光时系统报 1.0，要了以后才涨（出处 4）。
- iOS：`UIScreen.currentEDRHeadroom`、`potentialEDRHeadroom`；没有通知，画的时候每帧问一次，停着的窗口定时看（§5 第 6 条，出处 5）。问一次 0.9 微秒（iPad Pro M4）。

真机上量到的（iPad Pro M4，iPadOS 26.6.1，120 Hz，检查程序的“颜色”页，2026-12-31）：

| 量什么 | 结果 |
|---|---|
| 余量 | 要高光以前 1.2 倍，要了以后 1.8 秒里升到 16 倍（最多也是 16），是连续涨的 |
| 关掉宽颜色（浮点 → 普通） | 最长的一帧 8.3 毫秒，一帧没漏 |
| 再打开（`auto`，页面上有 HDR 画面） | 最长 16.7 毫秒，漏一帧。换了两次：先到 P3，画过一帧知道有高光，13 毫秒后换到浮点 |
| 第一次打开 | 最长 33.3 毫秒。这时要建浮点格式的管线，还在录短片、起解码器 |
| 读回像素和标准算的比 | 147 个数全对，最差的用掉允许误差的 62 % |
| 录 10 位 HLG 再放 | 能，不经过处理器；系统解出来还知道是 HLG、BT.2020 |

- Wayland：SDL3 的 `SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT`、`SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT` 和 `SDL_EVENT_WINDOW_HDR_STATE_CHANGED`。

### 10.3 Android

- 屏幕是什么：`Display.isWideColorGamut()`；`isHdrSdrRatioAvailable()` 而且系统是 15 以上时是 HDR。白是 1，多少尼特系统不说。
- 余量：`Display.getHdrSdrRatio()`，变了由 `registerHdrSdrRatioChangedListener` 通知；最多多少 16 以上才说（`getHighestHdrSdrRatio()`），15 上“最多”就写现在的。和苹果一样是连续动的，变 5 % 以上才发事件。
- 要高光：`SurfaceView.setDesiredHdrHeadroom()`，要的是屏幕最多能给的；不要时写 1。只改我们自己这一层，窗口的颜色模式不动。14 上有 `SurfaceControl.Transaction.setExtendedRangeBrightness`，但文档不许对 `SurfaceView` 的 `SurfaceControl` 做换父层以外的事，所以 14 只报广色域。
- 仓库按 API 34 编译，后两个方法按名字找，找不到就当没有。

真机上量到的（检查程序的“颜色”页，2026-12-31）：

| 量什么 | 手机（Android 16，Vulkan，120 Hz） | 平板（Android 13，GLES3，60 Hz） |
|---|---|---|
| 系统说我们这一层是什么（`dumpsys SurfaceFlinger`） | `V0_SCRGB_LINEAR`，要 8 倍 | `DISPLAY_P3`，整块屏跟着换到 P3 |
| 余量 | 要高光以前 1 倍，5.7 秒里连续升到 7.6 倍（最多 8），不要以后慢慢降 | 没有 |
| 写进去的数，从画布的另一头读回来 | 8 位的 P3 一级不差；浮点的 −0.25、1、3 原样 | 8 位的 P3 一级不差 |
| 读回像素和标准算的比 | 147 个数全对，最差的用掉允许误差的 62 % | 135 个数全对，同左 |
| 10 位 HLG 录了再放 | 能，不经过处理器，一张没漏 | 不能：没有 10 位的编码器，画一张 PQ 的代替 |
| 换一次交换链 | 6 毫秒 | 没有单独量 |
| 关掉宽颜色，最长的一帧 | 72 毫秒，其中 47 毫秒是普通窗口里画 HDR 视频的管线第一次用到，当场编 | 没有在动的东西，量不到 |
| 再打开（`auto`） | 27–38 毫秒：先到 P3，再到浮点 | 同上 |

读回来的数说明写对了，合成器说明系统认了。看起来对不对要人看，还没有看过。

## 11. 出处

1. Microsoft，*Use DirectX with Advanced Color on high/standard dynamic range displays*：浮点交换链默认是 `RGB_FULL_G10_NONE_P709`；HDR 屏上 1.0 是 80 尼特，SDR 广色域屏上是屏幕的白；普通应用建议用 FP16；`IDXGIOutput6` 分不出 SDR 广色域屏；重建交换链会黑一下。<https://learn.microsoft.com/windows/win32/direct3darticles/high-dynamic-range>
2. Microsoft，`DXGI_COLOR_SPACE_TYPE`。<https://learn.microsoft.com/windows/win32/api/dxgicommon/ne-dxgicommon-dxgi_color_space_type>
3. Microsoft，`DISPLAYCONFIG_SDR_WHITE_LEVEL`。<https://learn.microsoft.com/windows/win32/api/wingdi/ns-wingdi-displayconfig_sdr_white_level>；`DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2` 的字段以 Windows SDK 10.0.26100.0 的 `wingdi.h` 为准（网页上没有单独一页）。
4. Apple，WWDC21 *Explore HDR rendering with EDR*：浮点格式加扩展的颜色空间，1.0 是 SDR 白，超过现在的余量会被截断。<https://developer.apple.com/videos/play/wwdc2021/10161/>
5. Apple，WWDC22 *Explore EDR on iOS*。<https://developer.apple.com/videos/play/wwdc2022/10113/>；`CAMetalLayer`：<https://developer.apple.com/documentation/quartzcore/cametallayer>。`colorspace`（macOS 10.11、iOS 8）默认是空的，“indicating that the rendered content isn't color-matched”；`wantsExtendedDynamicRangeContent`（macOS 10.11、iOS 16）默认关，屏幕上有任何一层打开它，“all rendered content is clamped to the screen's maximumExtendedDynamicRangeColorComponentValue value rather than 1.0”。`NSScreen.maximumExtendedDynamicRangeColorComponentValue`（macOS 10.11）在没有内容要高光时是 1.0，值变了会发 `didChangeScreenParametersNotification`；`UIScreen.currentEDRHeadroom` 要 iOS 16。
6. Khronos，`VkColorSpaceKHR`：<https://docs.vulkan.org/refpages/latest/refpages/source/VkColorSpaceKHR.html>；`EGL_EXT_gl_colorspace_display_p3_passthrough`：<https://registry.khronos.org/EGL/extensions/EXT/EGL_EXT_gl_colorspace_display_p3_passthrough.txt>；`EGL_EXT_gl_colorspace_scrgb`（0 到 1 是 0 到 80 尼特，编码由应用做）：<https://registry.khronos.org/EGL/extensions/EXT/EGL_EXT_gl_colorspace_scrgb.txt>
7. W3C，*PNG Specification (Third Edition)*，表 1“Color Chunk Priority”、`cICP`、`mDCV`、`cLLI`。<https://www.w3.org/TR/png-3/>
8. ITU-R BT.2408-9（2026-03）：HDR 参考白 203 cd/m²，附录 5 的 maxRGB。<https://www.itu.int/dms_pub/itu-r/opb/rep/R-REP-BT.2408-9-2026-PDF-E.pdf>
9. ITU-R BT.2390-8（2020-02）：EETF 和它的样条。<https://www.itu.int/dms_pub/itu-r/opb/rep/R-REP-BT.2390-8-2020-PDF-E.pdf>；ITU-R BT.2100（PQ、HLG 的公式）：<https://www.itu.int/rec/R-REC-BT.2100>
10. Android，`ADataSpace`：<https://developer.android.com/ndk/reference/group/a-data-space>；`Display.getHdrSdrRatio()`（API 34）、`getHighestHdrSdrRatio()`（API 36）：<https://developer.android.com/reference/android/view/Display>；`SurfaceView.setDesiredHdrHeadroom()`（API 35）、`getSurfaceControl()` 的限制：<https://developer.android.com/reference/android/view/SurfaceView>；原生程序的广色域：<https://developer.android.com/training/wide-color-gamut>
11. Wayland，`color-management-v1`：<https://wayland.app/protocols/color-management-v1>
12. ICC.1:2022（配置文件第 4.4 版）：<https://www.color.org/specification/ICC.1-2022-05.pdf>。`cicp` 标签在 §9.2.17，旧 `Lab` 编码在表 42、43，`mAB ` 在 §10.12。
13. W3C，*CSS Color Module Level 4*（`color()`、`oklch()` 的写法）：<https://www.w3.org/TR/css-color-4/>
14. Microsoft，`MF_MT_MAX_LUMINANCE_LEVEL`、`MF_MT_MAX_MASTERING_LUMINANCE`：单位是尼特。<https://learn.microsoft.com/windows/win32/medfound/mf-mt-max-luminance-level>、<https://learn.microsoft.com/windows/win32/medfound/mf-mt-max-mastering-luminance>

## 12. 分几批做

每批单独能用、能审，前一批不等后一批。

1. **画布**：`EXTENDED_SRGB` 目标、`LNV_PAINT_WIDE`、滤镜和混合的截断、浮点中间纹理、`lnv_render2d_output`、Core 的换算。离屏就能全部测完。
2. **窗口，Windows**：交换链的颜色空间（D3D11、D3D12、Vulkan）、查屏幕、开关、跟着变、`auto`。带一个给负责人看的演示：同一张图左边普通、右边 P3，一条亮度从 1 到 8 的灰带，一段 HDR 视频。
3. **图片**：说明的读取、矩阵和灰度的 ICC、PNG 的块、浮点图片、图片提供者、动图。
4. **视频**：PQ、HLG、色调映射、元数据。不依赖第 2 批：普通窗口里就看得出差别，可以最先做。
5. **属性和主题**：`COLOR_WIDE`、节点自己画的部分、布局文件。
6. **其他系统**：Metal（macOS 和 iOS）做完了，2026-12-31，`T7-IOS-01`。Android 做完了，2026-12-31，`T7-AND-01`。Wayland 做完了，2027-01-02（Vulkan + SDL3 属性/事件，用可替换函数表测试；未在真实 `color-management-v1` 合成器上测试）。

写的顺序是 4、1、2、3、5。

## 13. 体积和代价

体积在 Release、x64、MSVC 上量，三种着色器格式（DXBC、DXIL、SPIR-V）都在内，和动颜色之前的 `ae6abd21b` 比；速度在 RTX 4070 Laptop 上量。

| 量什么 | 目标 | 实际 |
|---|---|---|
| 不用这些的界面程序（`hello-ui`） | 多 2 KB 以内，其中 UI 那一批 0.6 KB 以内 | **少 28 KB**。颜色本身多 18 KB（滤镜的着色器 6.7，三个 GPU 后端和交换链 4.5，画布 3.2，App 和平台 2，UI 1.0，图片 0.6），视频的着色器和代码改成用到才链接，少 46 KB |
| 叫了 `lnv_window_color_*()` 的程序 | 再多 8 KB 以内 | 24 KB。压过一次（原来 35 KB，见 §17）。输出的着色器三种格式一共 12 KB，写目标时漏算了 SPIR-V；App 和查屏幕的代码 7.5 KB |
| `lnv_image_color_*()`：读说明、矩阵 ICC、转换 | 9 KB 以内 | `srgb` 19.5 KB，`wide` 22 KB。压过一次（原来 22.5 KB）。三种容器各要自己找说明（4 KB），ICC 3.4 KB，HDR 的映射、`iCCP` 的解压、16 位的 PNG 都没有算进目标 |
| 视频的 PQ、HLG、色调映射 | 着色器每种格式多 1.5 KB 以内 | DXBC 多 6 KB，DXIL 4 KB，SPIR-V 7.7 KB。压过一次（原来 7.9、4.6、12.1 KB）。两种曲线、BT.2390、两套原色、色域的收拢就要这么多；只有画视频或 HDR 图片的程序才带 |
| `render2d.unused_styles`、`ui.unused_styles`、`image.unused_codecs` | 没有叫到的一个都不在 | 是；视频也加进了前两个检查 |
| 普通窗口、宽窗口在普通屏幕上 | 显存、绘制次数都不变 | 是：这时直接画到交换链，没有中间纹理（App 的 `color.` 用例查目标的格式和纹理的个数） |
| 宽窗口在 1920 × 1080 | 显存多 41 MB（`SCRGB_LINEAR`：交换链三张从每像素 4 字节变成 8 字节，加一张 8 字节的中间纹理）或 17 MB（`DISPLAY_P3`）；输出一遍 0.1 毫秒以内，整个界面不超过普通窗口的 1.5 倍 | 显存按格式算出来就是这些。一页界面在 D3D11 从 0.100 毫秒变成 0.136（P3）、0.131（scRGB），在 D3D12 从 0.100 变成 0.150、0.141 |
| 图片转换，200 万像素，矩阵 ICC → sRGB | 25 毫秒以内，单线程 | JPEG 24 毫秒，PNG 25 毫秒 |

## 14. 不做什么

- **CMYK**，包括 CMYK 的 JPEG 和软打样（1.x 另议）。
- **只有查找表的 ICC 配置文件**（`mft1`、`mft2`、`mAB `）：按 sRGB 显示，`ignored` 为真。主要是打印机和扫描仪的文件，1.x 再议。
- **控件内部的宽颜色**：主题的强调色是宽颜色时，`background`、边框这些节点自己画的部分是宽的，控件内部画的部分（开关的底、滑块、进度条、选中的行）是最接近的 sRGB。布局里 `bind` 的表达式把颜色当字符串传，也只传得出最接近的 sRGB。两种挨在一起时，在广色域屏上能看出一点差别；要完全一样，两处都用 sRGB 的颜色。
- **读屏幕自己的 ICC 配置文件**。Windows 没开自动色彩管理的广色域屏、X11，颜色和现在一样偏艳。自己按屏幕配置文件转换要每屏一张立方体、换屏时重画，而系统正在接手这件事。
- **10 位 PQ 交换链**。微软建议普通应用用浮点（出处 1）；PQ 省一半显存，但不能透明、不能混合，而且要多一种格式和一条输出路径。只提供 PQ 的 Linux 环境因此没有 HDR，如实报告。
- **把 HDR 元数据交给系统做色调映射**（`SetHDRMetaData`、`edrMetadata`）：我们自己映射，每个平台结果一样。
- **增益图**（Ultra HDR 的 JPEG、Apple 的 HDR 照片）：显示它的 SDR 底图。AVIF、JPEG XL、HEIC 没有解码器，不在本文。
- **动态元数据**（HDR10+、杜比视界）：按静态的放。
- **只收 `LnvColor8` 的参数不扩**：图片的 `tint`、阴影和滤镜的颜色、网格、富文本里每段字的颜色。要宽颜色的阴影，画一个 `lnv_paint_wide` 的形状再加模糊。
- **3D 的结果不超过白**：材质和灯光的亮度怎么对应屏幕余量要另外设计。
- **导出图片**时写 ICC 或 `cICP`：现在没有图片编码器的公共接口。
- **同一个窗口里切换成线性光混合**：要线性混合的内容，先画到现有的线性目标（`_SRGB` 或 `RGBA16_FLOAT`）再当纹理画上来，和现在一样。
- `LnvColor8` 不变，也不加“16 位颜色”。

## 15. 测试

不开窗口、不碰系统设置；换屏幕靠替身。

- **换算**：每个矩阵由原色坐标重算，差 1e-6 以内；`encode`、`decode` 往返；`lnv_color_fit_srgb8` 对随机颜色：明度的差和偏离原来色相的距离在 Oklab 里都不到 0.025，放得下的颜色不变。
- **画布**：同一组界面场景画到 `BGRA8` 和 `EXTENDED_SRGB`，后者经 `lnv_render2d_output` 换算回 8 位，和参考图比，用参考图自己的规则：差 2 级以上的像素不超过 0.1%（这条证明“普通颜色不变”，跑全部已有的参考图场景；两个场景放宽，见 §17）；宽纯色、宽渐变、宽文字读回浮点和公式对照；§6 表里每一行一个用例；下面是 P3 照片时每种混合模式盖一层透明的，画面不变。
- **输出**：两种颜色空间和 C 里照公式写的对照；`white` 3、`headroom` 1.5；半透明；NaN 不出现。
- **参考图**：`r2d_wide_100`（浮点，读回后存成两倍宽的 8 位图：左边 0..1，右边 −0.5..2）五个后端；原有的参考图一张都不许变。
- **窗口**：假的平台层和假的 GPU：§3.3 的表逐格；普通 → 广色域 → HDR → 普通来回，每次换了几次交换链；只有亮度变时不换；换失败时退回并且不反复试；`auto` 开和关的时机，`ON_DEMAND` 时 2 秒后关上并且之后没有帧；设备丢失；一帧里不变。
- **Windows 查屏幕**：替身给出类型 15、只有类型 9、都没有、`SDRWhiteLevel` 是 0、`MaxLuminance` 是 0、两块屏幕、镜像。
- **图片**：自己生成的小文件，每种说明一个：Display P3、Adobe RGB、灰度、`gAMA` 2.2 / 1.8、`cICP` 的 PQ 和 HLG、v2 和 v4、`curv` 的三种、`para` 的五种；期望值由 Python 里另写的一份算出来，差 1 级以内（浮点 1/1024）。只有 `mft1`、`mft2`、`mAB ` 的被忽略，不崩，像素不变。优先级：同一个 PNG 里放四种互相矛盾的说明。sRGB 的配置文件：像素逐字节不变。坏的：截断在每一个字节、偏移溢出、标签重叠、JPEG 缺段和重号、解压炸弹（4 MiB 停）。
- **fuzz**：`fuzz_image_color`（三种容器找说明）、`fuzz_icc`（配置文件到 16 个像素的转换）。种子放仓库里已有的图片和上面生成的文件。
- **视频**：`render2d_yuv` 对 PQ、HLG 的色块和 C 里的公式对照，§9 的表；余量 1、2、5；普通目标里没有负数；SDR 的帧逐像素不变；MP4 的 `mdcv`、`clli` 读对、长度不对时忽略。
- **界面**：令牌和属性写宽颜色、读回来一样；普通到宽的过渡；五个后端各一张 `ui_wide_accent`。
- **体积**：§13 的每一行，“没有用到就不链接”加在已有的三个检查里。
- 负责人看：第 2 批的演示，在一块 HDR 屏上，拖到另一块屏、开关 HDR、调 SDR 亮度。

## 16. 审代码时先看哪里

1. 普通窗口的路有没有任何改动：参考图、`saturate` 换成 `clamp` 以后的字节码。
2. 预乘和编码的先后：先除开、再解码；两处都做错会互相抵消一半，画面看着“差不多”。
3. ICC：每个偏移加长度用不会溢出的写法；表的项数乘字节数。
4. 换交换链时旧的后备缓冲是不是都放开了（D3D11 的 `ResizeBuffers` 失败多半因为这个）。
5. `auto` 会不会在两种状态之间来回跳。

## 17. 做的时候和上面不同的地方

正文已经改成现在的样子，这里只记改了什么、为什么。

- **编码只有一个名字**：`LnvGpuEncoding` 放在 `gpu.h`，画布、3D、App 都用它，不另起 `LnvRender2DEncoding`。两套同值的常数只会让人问“用哪个”。
- **电影院的 P3**（H.273 的原色 11，白点不是 D65）当 `P3_D65`：白显示成屏幕的白，只有很小的色差；另加一种原色不值。
- **`lnv_color_fit_srgb8` 不先除以 sRGB 里的最大分量**：那样 P3 的红、橙会明显变暗变灰。改成 CSS Color 4 的做法（§4.1），“比白亮”按 P3 量。
- **过亮的颜色在画的时候缩小**，不等到输出那一遍；输出那一遍只截断，而且在 BT.2020 里截（§7）。
- **滤镜和混合不“加回截掉的差”**（§6）：黑色正片叠底会剩下比白亮的部分，黑白的查找表会剩下颜色。
- **透明度截到 1**：在浮点目标里 `ADD` 会让图层的透明度大于 1，合成时把底色倒扣成负的；8 位目标里是格式挡住的。
- **“差 1 级以内”改成参考图自己的规则**（2 级，0.1%）：普通窗口每经过一层就取整一次，几层阴影叠着时两边能差 2–3 级，宽的那边更准。`r2d_effects_100` 放宽到 1.6%（浮雕卷积把 8 位取整的误差放大到 9 倍，锐化、斜面也放大），`ui_effects_light_100` 放宽到 0.15%（描边用阈值认边缘，个别像素落在另一边）。
- **3D 视口外面的清除色**：写进 8 位目标时原来没有编码（0.2 写成 51，应该是 124），一起改了（KI-2244）。
- **问颜色空间时把已有的交换链交给后端**：DXGI 只肯对着一条交换链回答，而且看它当前的缓冲格式，所以后端要先换格式再问。公共函数不变，后端的 `surface_color_spaces` 多一个参数。
- **`format` 写 0 而颜色空间没变时，格式也不变**：重复叫同一个设置不该重建缓冲。
- **设备丢失以后先恢复原来的颜色空间**，做不到才回到 `SRGB`，App 再按第 2 步定；不会每次都先闪一下普通的样子。
- **自己问的时候发现的变化不发事件**：问的人已经拿到新的值了。事件只在系统通知、窗口被激活时发。
- **镜像的两块屏幕**取两块都能做到的，白和最大亮度取低的那块。
- **`auto` 的 2 秒从第一帧没有高光的画面算起**，不是从最后一帧有高光的算起：窗口停在一张 HDR 图片上时没有新的帧，亮度要一直在。
- **`auto` 只看得见画布画的**：控件和 `lnv_app_render2d` 画的。应用自己另建的 `Render2D`、`Render3D` 画高光时用 `hdr`，注释里写了。
- **`lnv_window_set_color` 用在自带 `format` 的窗口上**返回 `LNV_ERR_PRECONDITION`；DockSpace 拖出来的浮动窗口跟着主窗口。
- **有 `color` 的窗口会建 `lnv_app_render2d`**：最后一遍要用它，没有界面的窗口也一样。
- **忘了传 `encoding` 的日志做到了**：调试构建里，App 发现帧回调按普通编码画了它的中间纹理，就记一条，每个窗口一次；只认得 `lnv_app_render2d` 画的。
- **`LnvImageColor` 改叫 `LnvImageColorMode`**：前一个名字已经是 `lnv_image_main_colors` 的结果。
- **动图没有 `wide`**：`LnvImageAnimation` 的帧是 8 位的公共格式，改成两种会动到每一个用它的地方，而宽色的动图很少见。
- **认 sRGB 时看矩阵，不看 6 个纯色**：纯色走完矩阵和曲线，暗的分量在编码后会放大误差，常见的 `sRGB2014` 都会差出 1/512。
- **坏的说明落到下一种**：文件里同时有坏的 `iCCP` 和好的 `gAMA` 时，用 `gAMA`，不是整个不管。
- **灰度配置文件用在彩色图上当坏的**：标准不允许，照着算会把颜色弄乱。
- **宽颜色的值带着最接近的 sRGB 颜色**（§4.6）：`lnv_color_fit_srgb8` 连同 Oklab 的换算有 2.3 KB，要是每个控件画的时候自己算，不用宽颜色的程序也得带着它。过渡中的 `nearest` 由两头的 `nearest` 插出来，不重新算，结束时不会跳一下。
- **过渡在 Oklab 里**：原来写的“编码后的空间”是记错了，`COLOR` 的过渡一直在预乘的 Oklab 里算；两种走不同的空间，中间的颜色会不一样。
- **`.lnvlb` 的版本号只在用到时才是 2**：每个文件都加 1 的话，没用宽颜色的布局也要和运行时一起升级。
- **布局里 sRGB 放得下的 `color()`、`oklch()` 编成普通颜色**：`oklch` 也是写普通颜色的好办法，不该因为写法不同就要新的运行时。
- **取色时保留原来的写法**：颜色没动就把原文放在第一项；动过的宽颜色多给一项 `oklch(…)`。
- **绑定时不放行的类型照旧报错**：宽颜色只能绑到 `COLOR` 和 `BRUSH` 属性上。
- **`inspect` 输出最接近的 `#RRGGBBAA`**，协议不变。
- **没有单独的 `image.unused_color`**：和编解码器同一个检查，多编两个程序不值。
- **视频用到才链接**：`render2d.c` 原来一开始就建视频的着色器，每个程序都带着，不管有没有视频。现在在 `yuv.c` 里，第一次画的时候才建；`VideoView` 从 `lnv_video_view_set_frame` 那里拿到画它的函数，所以注册了全部控件、但不放视频的程序也没有它。
- **视频的着色器只有一条转换的路**：先是普通视频、HDR 视频、HDR 图片各写各的，逐个分量算；合成一条以后，为颜色多出来的部分少了四分之一。输出的两个变体也合成了一个，顶点着色器借用滤镜的。
- **余量的事件有门槛**（§5 第 6 条，Metal 那一批）：iPad 上余量每一帧都在动，每变一点就发事件的话，静止的窗口会一直重画。
- **Metal 换颜色空间后的第一帧和图层的设置在同一个事务里提交**（`presentsWithTransaction`）：图层的颜色空间马上生效，画面要等显示，分开提交的话，旧的一张会用新的颜色显示一下。
