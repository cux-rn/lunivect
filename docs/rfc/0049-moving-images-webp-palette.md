# RFC-0049：会动的图片、WebP、从图片取颜色

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-11`、`T6-PAR-06`
- 模块：`Lunivect::Image`、`Lunivect::UI`
- 取代：`RFC-0029` §9.1、§9.2 的草稿；§9.3（设计令牌导入工具）不进 1.0，见 §7

## 1. 做什么

| 要做的 | 例子 |
|---|---|
| 会动的 GIF、APNG、WebP | 聊天里的表情、网页上存下来的图 |
| 不动的 WebP | 现在很多网站只给 WebP |
| 从图片取几个主要的颜色 | 按封面给播放器配色 |

不做：写这些格式；AVIF、HEIC（以后走系统的解码器）；TIFF、BMP、ICO、TGA。

**只用 PNG 和 JPEG 的程序不能变大。** GIF 和 WebP 的解码器各在一个文件里，用到才链接。

## 2. 解码器按需链接

```c
/* A format that this program can read besides PNG and JPEG. Static, never freed. */
typedef struct LnvImageCodec LnvImageCodec;
LNV_API const LnvImageCodec *lnv_image_codec_gif(void);
LNV_API const LnvImageCodec *lnv_image_codec_webp(void);

#define LNV_IMAGE_FORMAT_GIF 3u
#define LNV_IMAGE_FORMAT_WEBP 4u
```

- `LnvImageDecodeDesc` 和 `LnvImageProviderDesc` 末尾各加 `const LnvImageCodec *const *codecs; uint32_t codec_count;`（默认空；最多 8 个；数组在提供者活着的时候一直有效）。没有给的格式返回 `LNV_ERR_UNSUPPORTED`，`lnv_context_last_error` 里写明要加哪一个：`GIF: pass lnv_image_codec_gif() in codecs`。
- `lnv_image_detect` 认得四种格式，不需要解码器。`lnv_image_info` 对 GIF 和 WebP 自己读文件（宽、高、有没有透明），也不需要解码器。GIF 要走到第一帧：第一帧比声明的画面大时，画面跟着变大，和浏览器一样。`has_alpha` 说的是会不会出现透明，会动的 WebP 和多于一帧的 APNG 都算会。
- `lnv_image_decode` 对会动的图给第一帧（合成好的）。
- 解码用 Wuffs（已经在 `third_party`），每个解码器一个 `.c`，各自把需要的模块编进去；Wuffs 的基础部分会重复几份，量出来写进交接。

## 3. 一帧一帧地解

```c
typedef struct LnvImageAnimation LnvImageAnimation;

typedef struct LnvImageAnimationDesc {
    uint32_t size;
    LnvImageAlpha alpha;              /* of the frames */
    LnvImageLimits limits;            /* 0: 4096 x 4096 */
    const LnvImageCodec *const *codecs;
    uint32_t codec_count;
} LnvImageAnimationDesc;
LNV_INLINE LnvImageAnimationDesc lnv_image_animation_desc_default(void);

typedef struct LnvImageAnimationInfo {
    LnvImageFormat format;
    uint32_t width, height;
    uint32_t frame_count;             /* 0: not known before the end (GIF) */
    uint32_t loop_count;              /* how often it is shown; 0: for ever */
    bool has_alpha;
} LnvImageAnimationInfo;

typedef struct LnvImageFrame {
    const uint8_t *pixels;            /* RGBA8, the whole picture; until there is another frame, or an error */
    uint32_t stride;
    uint32_t index;                   /* from 0 */
    int64_t duration_ns;              /* how long it is shown */
    uint32_t dirty_x, dirty_y, dirty_width, dirty_height;   /* what differs from the frame before */
} LnvImageFrame;

/* `data` stays until lnv_image_animation_destroy. A file with one frame is fine. */
LNV_API LnvResult lnv_image_animation_create(LnvContext *ctx, const void *data, size_t size, const LnvImageAnimationDesc *desc,
                                             LnvImageAnimation **out_animation);
LNV_API void lnv_image_animation_destroy(LnvImageAnimation *animation);
LNV_API LnvResult lnv_image_animation_info(const LnvImageAnimation *animation, LnvImageAnimationInfo *out_info);
/* LNV_ERR_NOT_FOUND after the last frame: lnv_image_animation_rewind starts again. */
LNV_API LnvResult lnv_image_animation_next(LnvImageAnimation *animation, LnvImageFrame *out_frame);
LNV_API LnvResult lnv_image_animation_rewind(LnvImageAnimation *animation);
```

都是 `@stability experimental`，在 `image.h`；一个对象同时只能有一个线程用，不限定是哪一个。

- 每一帧都是合成好的整张图：处理方式（留着、清成透明、恢复前一帧）和混合方式（盖上去、叠加）在里面做。只有遇到“恢复前一帧”时才多分配一张图。
- 时长：GIF 写 0 或 10 毫秒的，按 100 毫秒算，和浏览器一样；别的格式写 0 的也一样。上限 10 分钟。
- 播放次数：GIF 没有循环扩展的是 1 次；`NETSCAPE2.0` 写 n 的是 n + 1 次，写 0 是一直播；APNG 和 WebP 写几次就是几次。
- 坏文件：缺的地方是透明或者画面原来的内容，不会是没有初始化的内存。第一帧就坏，`create` 失败。后面的帧坏了，`next` 返回 `LNV_ERR_INVALID_DATA`，之后和播完一样，可以 `rewind`。数据截断的最后一帧不给出来。
- 动的 WebP：Wuffs 只认不动的，所以自己读 `VP8X`、`ANIM`、`ANMF`，每个 `ANMF` 里的 `ALPH` / `VP8 ` / `VP8L` 拼上文件头交给 Wuffs。帧的位置和大小先核对，再分配。
- 一帧的代价不超过整张图一次复制加一次解码；没有后台线程，要在别的线程解就自己开任务。

## 4. 控件 `AnimatedImage`

从 `Image` 派生，`fit`、`tint` 一样。`lnv_ui_register_widget_animated_image(ui)` 单独登记，不在 `LNV_WIDGETS_PRO` 里。控件编号 53，属性 `playing` 218、`playbackSpeed` 219。`UI` 不依赖 `Image`，所以控件只认一个小接口，图片从哪里来都行（精灵图、自己画的帧）：

```c
/* ui.h */
typedef struct LnvUiFrame {
    const void *pixels;                    /* RGBA8, straight alpha, the whole picture; stays as it is until `next` gives another one */
    uint32_t row_pitch;                    /* bytes per row; 0 = width * 4 */
    int64_t duration_ns;
    uint32_t dirty_x, dirty_y, dirty_width, dirty_height;   /* what differs from the frame before */
} LnvUiFrame;

typedef struct LnvUiFrames {
    uint32_t size;
    void *user;
    uint32_t width, height;
    uint32_t loop_count;                   /* 0: for ever */
    /* The next frame; `restart`: the first one again. LNV_ERR_NOT_FOUND after the last one; any other error ends this time through as well. */
    LnvResult (*next)(void *user, bool restart, LnvUiFrame *out_frame);
    void (*release)(void *user);           /* optional; once, when the widget needs it no more */
} LnvUiFrames;
LNV_API LnvResult lnv_animated_image_set_frames(LnvUi *ui, LnvNode node, const LnvUiFrames *frames);   /* NULL: none */
```

`lunivect/image_ui.h` 是只有头文件的桥，和 `media_ui.h` 一样：`lnv_animated_image_set(ui, node, animation)` 把 `LnvImageAnimation` 交给控件，控件负责销毁它。返回错误时它还是调用者的，控件里原来的也不变；给的是控件已经有的那一个，就从头再放。

| 属性 | 类型，默认 | 意思 |
|---|---|---|
| `playing` | `Bool`，`true` | 关掉就停在这一帧 |
| `playbackSpeed` | `Float`，1 | 0.1–10 |
| 事件 `onFinish` | | 有限次的播完了 |

- 播完停在最后一帧。看不见（隐藏、滚出去、窗口没有画）时停住，再看见时接着放。做法是：每次画的时候约好下一帧的时间，没有画就没有下一帧。
- 一帧的时间从第一次被看见算起，不是从 `lnv_animated_image_set_frames` 算起。改速度对正在显示的这一帧也有效。
- 坏了的帧当作这一遍到头了。只有一帧、又要一直放的，问过一次就不再问。
- 减少动画时停在第一帧；`playing` 由应用从 `false` 改成 `true` 时照常放：那是用户点了播放。
- 落后时跳帧，不加速追：下一帧的时间从现在算。中间的帧仍然要解，因为后一帧靠前一帧。一次更新最多解 4 帧。
- 图放在一张单独的纹理里（`LNV_RENDER2D_IMAGE_DEDICATED`），每帧只传变了的那一块。比 `LNV_GPU_TEXTURE_SIZE_LIMIT` 大的，`lnv_animated_image_set_frames` 返回 `LNV_ERR_LIMIT_EXCEEDED`。
- `lnv_ui_needs_frame`：没有到下一帧的时间时为假，给出那个时间。
- 设备丢失以后，用最后一帧重建。控件不另存一份像素，用的是来源给的那一份，所以来源要把它留到给出下一帧为止（`LnvImageAnimation` 本来就是这样）。

## 5. 取颜色

```c
typedef struct LnvImageColor {
    LnvColor8 color;
    float share;                      /* of the pixels, 0..1 */
} LnvImageColor;

/* The main colours of a picture, the most frequent one first; the same picture gives the same colours on every machine. */
LNV_API LnvResult lnv_image_main_colors(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t stride, LnvImageColor *out_colors,
                                        uint32_t max_colors, uint32_t *out_count);
/* One of them as an accent colour: lively, and at least 3:1 against `background`. False: the picture is grey. */
LNV_API bool lnv_image_accent_color(const LnvImageColor *colors, uint32_t count, LnvColor8 background, LnvColor8 *out_accent);
```

- 输入是不预乘的 RGBA8。透明度不到一半的像素不算；一个都不剩，数目是 0。
- 做法：隔几个取一个，最多 128 × 128 个点；在 Oklab 里先按 5 位量化成格子（灰色在格子中间，不在两格的边上），从最多的格子开始选种子，种子之间至少隔 0.12，再做 8 轮聚类；隔得比 0.08 近的两类合并。`max_colors` 是 1–16。不用随机数。只有把颜色换成 Oklab 和换回来用浮点数，中间全部用 1/65536 的整数算，所以五个平台的结果一样。
- 用大约 80 KB 栈，不分配内存。自己开的线程栈很小（例如 musl 的 128 KB）时要留出来。
- `lnv_image_accent_color`：按 `彩度 × sqrt(share)` 挑，明度往里调到和背景的对比度够 3:1，彩度和色相尽量不变（sRGB 里没有那种颜色时会淡一些，多半是很亮的背景）。结果直接给 `LnvBuiltinThemeOptions.accent`。
- 代价：1024 × 1024 的图 0.6 毫秒。不链接任何解码器。

## 6. 代价

- 只用 PNG、JPEG 的程序：不变（1.0 之前的库和现在的一样，228,352 字节；`image.unused_codecs` 看着链接表）。
- 用到才多出来的（Windows x64，Release，整个程序的差）：

| | 多出 | 原来估的 |
|---|---|---|
| `lnv_image_codec_gif` | 24 KB | 15 KB |
| `lnv_image_codec_webp` | 92 KB | 60 KB |
| 两个都要 | 115 KB | 75 KB |
| `LnvImageAnimation`，含 APNG | 14 KB | 6 KB |
| `lnv_image_main_colors`、`lnv_image_accent_color` | 8 KB | 3 KB |
| 控件 `AnimatedImage` | 5 KB；程序里还没有 `Image` 控件时 8 KB | 4 KB |

  GIF 和 WebP 大部分是 Wuffs 的解码器，里面有 VP8 和 VP8L 两套。估得低了，功能不砍。
- 256 × 256 的 GIF 一帧不超过 0.5 毫秒。

## 7. 不做设计令牌导入

`RFC-0029` §9.3 想做一个把 Figma 导出的 JSON 转成主题文件的命令行工具。它是开发工具，不是界面框架的一部分，格式又在变；主题文件本来就是可以直接写的文本。不进 1.0，有人要用再说。`T6-FX-11` 里去掉这一项。

## 8. 测试

- 每种格式的处理方式、混合方式、播放次数、时长规则各一个用例；测试图由 `tests/image/make_test_images.py` 生成，参考帧由 Pillow 合成，逐像素比较（WebP 有损的差不超过 2）。
- 模糊测试：`fuzz_image_gif`、`fuzz_image_webp`、`fuzz_image_apng`，检查写不出界、`dirty` 在图里、帧和帧之间没有未初始化的内存；坏文件的 `rewind` 以后给出同样的帧。
- 控件：假时钟检查每一帧的时间、落后时跳帧、看不见时停、减少动画、设备丢失、换图片、销毁；`release` 正好一次。
- 取颜色：几张合成的图，结果写死；`accent` 对深浅两种背景的对比度。
- 参考图：`AnimatedImage` 停在第 2 帧，五个后端。
