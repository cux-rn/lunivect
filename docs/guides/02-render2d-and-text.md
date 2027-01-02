# 2. Render2D 与 Text 绘制

`Lunivect::Render2D` 提供与后端无关的 2D GPU 矢量化与图集批处理渲染（D3D11 / Vulkan / Metal）；`Lunivect::Text` 提供多脚本整形、双向排版、命中/光标计算、灰度与彩色字形光栅化。两者的桥接头文件为 `include/lunivect/render2d_text.h`。

完整接口见 [Render2D API 参考](../api/reference/render2d.md) 与 [Text API 参考](../api/reference/text.md)。

## 2.1 创建引擎与帧内绘制

```c
#include "lunivect/render2d.h"
#include "lunivect/render2d_text.h"

LnvRender2D *r2d = NULL;
LnvTextEngine *te = NULL;
LnvResult r = lnv_render2d_create(gpu_device, NULL, &r2d);
if (r != LNV_OK) { /* handle error */ }
r = lnv_text_engine_create(ctx, NULL, &te);
if (r != LNV_OK) { /* handle error */ }
```

在 `lnv_gpu_begin_frame` 之后，通过 `lnv_render2d_begin` 获取当前渲染目标的 `LnvCanvas *`，并在 `lnv_render2d_end` 结束批处理录制：

- **基本图元**：`lnv_canvas_fill_rect`、`lnv_canvas_stroke_rect`、`lnv_canvas_fill_rounded_rect`、`lnv_canvas_fill_ellipse`、`lnv_canvas_stroke_line`、`lnv_canvas_stroke_polyline`；
- **渐变与阴影**：线性/径向渐变画刷（`LnvPaint` 与 `LnvGradientStop`）与高斯盒阴影（`lnv_canvas_draw_box_shadow`）；
- **图片与九宫格**：`lnv_render2d_image_create`（或经 `Lunivect::Image` 解码 PNG/JPEG）、`lnv_canvas_draw_image`、`lnv_canvas_draw_nine_patch`、`lnv_canvas_draw_texture`；
- **矢量路径与裁剪**：使用 `LnvPathData`（经 `lnv_path_validate` 校验）调用 `lnv_canvas_fill_path`、`lnv_canvas_stroke_path`、`lnv_canvas_push_clip_path`；
- **状态栈、图层与混合**：`lnv_canvas_push_transform` / `lnv_canvas_push_clip_rect` / `lnv_canvas_push_clip_rounded_rect` / `lnv_canvas_push_opacity` / `lnv_canvas_push_blend` / `lnv_canvas_push_layer` 配合 `lnv_canvas_pop`（注意嵌套圆角/旋转裁剪的 `SCREEN`/`MULTIPLY` 已知限制见 `KI-042`）。

## 2.2 虚线、图案、网格渐变、混合与渐隐

![描边、填充、边框、渐隐边缘和 36 种混合模式](images/render2d-styles.png)

图中第一行：蚂蚁线选框、渐变圆点、修剪成进度环的圆弧、虚线路径、末段用虚线的折线图。第二行：棋盘格、转了 45° 的圆点图案、菱形渐变、4×4 网格渐变、四边不同的边框。第三行：上下渐隐的列表、左右渐隐的一排按钮、按常量次序排列的 36 种混合模式。

**描边**：形状、线型、画笔分开给出，三者可以任意搭配。每帧只改 `dash_offset` 就是蚂蚁线，几何不会重新生成。

```c
static const float ants[2] = {4.0f, 3.0f};
LnvCanvasShape frame = lnv_canvas_shape_rounded_rect(lnv_rect(20.0f, 20.0f, 200.0f, 120.0f), lnv_corner_radii(6.0f));
LnvCanvasPaint blue = lnv_canvas_paint_solid(lnv_color8(88, 101, 242, 255));
LnvCanvasStroke line = lnv_canvas_stroke_default(1.5f);
line.dashes = ants;
line.dash_count = 2u;
/* 每秒走 20 DIP。对一个周期（4 + 3）取余数：不取的话，程序开久了 float 不够精确，线会一跳一跳的。 */
line.dash_offset = -(float)fmod(20.0 * (double)lnv_time_now_ns() * 1e-9, 7.0);
line.flags = LNV_CANVAS_STROKE_FIT_DASHES;      /* 起点处没有接缝 */
lnv_canvas_stroke_shape(canvas, &frame, &line, &blue);

/* 进度环：同一个圆，只画前 70%。 */
LnvCanvasShape ring = lnv_canvas_shape_arc(lnv_vec2(320.0f, 80.0f), 40.0f, -1.5707963f, 6.2831853f);
LnvCanvasStroke part = lnv_canvas_stroke_default(8.0f);
part.stroke.cap = LNV_STROKE_CAP_ROUND;
part.trim_end = 0.7f;
lnv_canvas_stroke_shape(canvas, &ring, &part, &blue);
```

圆弧、直线、折线和路径只能居中描边。要画在路径的内侧或外侧，先用 `lnv_path_stroke_to_outline` 求出轮廓再填充。箭头等端点装饰由应用自己画。

**填充**：`LnvCanvasPaint` 包着一个 `LnvPaint`，另有图案、菱形渐变、画笔自己的变换；渐变默认加抖动，深色的大面积渐变看不出色阶。

图案要一张图片。在启动时创建一次，不要写在绘制的代码里：图片到下一次 `lnv_render2d_begin` 才能用，每帧创建一张，图案就一直不出现。

```c
static LnvResult board_create(LnvRender2D *engine, LnvRender2DImage *out)   /* 退出前调用 lnv_render2d_image_destroy */
{
    static const uint32_t pixels[4] = {0xFFF2E8E4u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFF2E8E4u};
    LnvRender2DImageDesc desc = lnv_render2d_image_desc_default();
    desc.width = desc.height = 2u;
    desc.pixels = pixels;
    return lnv_render2d_image_create(engine, &desc, out);
}
```

然后在每帧里：

```c
static LnvRender2DImage board;                             /* 启动时 board_create(r2d, &board) */
LnvCanvasPaint tiles = lnv_canvas_paint_solid(lnv_color8(255, 255, 255, 255));   /* 图案的着色，白色 = 原样 */
tiles.paint.kind = LNV_PAINT_PATTERN;
tiles.image = board;
tiles.tile = lnv_rect(0.0f, 0.0f, 16.0f, 16.0f);          /* 一格图案的位置和大小 */
tiles.sampling = LNV_CANVAS_SAMPLING_NEAREST;             /* 棋盘格要清楚的边 */
tiles.transform = lnv_mat3_rotate(0.7853982f);
LnvCanvasShape disc = lnv_canvas_shape_ellipse(lnv_rect(20.0f, 160.0f, 100.0f, 100.0f));
lnv_canvas_fill_shape(canvas, &disc, &tiles);

/* 2×2 个点的网格渐变，最多 8×8；`points` 不给时均匀分布。 */
static const LnvColor8 corners[4] = {{88, 101, 242, 255}, {250, 82, 130, 255}, {28, 194, 164, 255}, {255, 178, 66, 255}};
LnvCanvasMeshGradient mesh = lnv_canvas_mesh_gradient_default(lnv_rect(140.0f, 160.0f, 160.0f, 100.0f), 2u, 2u, corners);
lnv_canvas_draw_mesh_gradient(canvas, &mesh);
```

**四边不同的边框**，转角与 CSS 相同：

```c
LnvCanvasBorder border = lnv_canvas_border_default(lnv_rect(20.0f, 280.0f, 200.0f, 80.0f), lnv_insets(1.0f, 1.0f, 1.0f, 4.0f),
                                                   lnv_color8(221, 225, 236, 255));
border.radii = lnv_corner_radii(8.0f);
border.bottom = lnv_color8(250, 82, 130, 255);
lnv_canvas_draw_border(canvas, &border);
```

**混合**：`lnv_canvas_push_layer` 只有四种模式，不带额外的着色器；全部 36 种用 `lnv_canvas_push_blend_layer`。`DST_IN`、`DST_OUT` 这一类只作用于所在图层自己的内容，所以做蒙版时把内容和蒙版放进同一个图层。

```c
LnvPaint photo = lnv_paint_solid(lnv_color8(255, 178, 66, 255)), shade = lnv_paint_solid(lnv_color8(88, 101, 242, 200));
LnvCanvasLayer group = lnv_canvas_layer_default(), tint = lnv_canvas_layer_default(), mask = lnv_canvas_layer_default();
group.bounds = tint.bounds = mask.bounds = lnv_rect(240.0f, 280.0f, 160.0f, 80.0f);
tint.blend = LNV_CANVAS_BLEND_OVERLAY;
mask.blend = LNV_CANVAS_BLEND_DST_IN;
lnv_canvas_push_layer(canvas, &group);
lnv_canvas_fill_rect(canvas, group.bounds, &photo);
lnv_canvas_push_blend_layer(canvas, &tint);
lnv_canvas_fill_rect(canvas, group.bounds, &shade);
lnv_canvas_pop(canvas);
lnv_canvas_push_blend_layer(canvas, &mask);          /* 只留下椭圆里面的部分 */
lnv_canvas_fill_ellipse(canvas, group.bounds, &shade);
lnv_canvas_pop(canvas);
lnv_canvas_pop(canvas);
```

**渐隐边缘**：内容还没完的那一边逐渐变透明。宽度取“渐隐宽度”和“朝那一边还能滚动的距离”中较小的一个，滚到头时就自然没有了。

宽度全是 0 时它只是裁剪，不是图层，所以没有渐隐时不花时间。如果外面有 `lnv_canvas_push_opacity`、里面又有互相重叠的半透明内容，或者里面用 `DST_IN` 这类会清掉背景的混合模式，两种情况看起来不同；这时自己在外面加一个 `lnv_canvas_push_layer`。

```c
float scroll_y = 120.0f, content_height = 900.0f, view_height = 300.0f;   /* 应用自己的滚动状态 */
const float fade = 24.0f, above = scroll_y, below = content_height - view_height - scroll_y;
LnvInsets widths = lnv_insets(0.0f, above < fade ? above : fade, 0.0f, below < fade ? below : fade);
lnv_canvas_push_edge_fade(canvas, lnv_rect(420.0f, 20.0f, 200.0f, view_height), widths);
/* 在这里画列表的内容 */
lnv_canvas_pop(canvas);
```

**很多条曲线**：节点图的连线、时间线、图表用 `lnv_canvas_stroke_curves`，一次最多 65 536 条，每条有两端的颜色和粗细。10 000 条在台式机的显卡上约 2 毫秒，视野外的几乎不花时间。端点是直切的；要圆头、虚线或修剪，用 `lnv_canvas_stroke_shape`。

```c
LnvCanvasCurve wires[2];
for (int i = 0; i < 2; ++i) {
    float y = 400.0f + 40.0f * (float)i;
    wires[i].p[0] = lnv_vec2(20.0f, y);
    wires[i].p[1] = lnv_vec2(100.0f, y);            /* 两个控制点让它水平地离开和到达 */
    wires[i].p[2] = lnv_vec2(120.0f, y + 60.0f);
    wires[i].p[3] = lnv_vec2(200.0f, y + 60.0f);
    wires[i].from = lnv_color8(88, 101, 242, 255);
    wires[i].to = lnv_color8(250, 82, 130, 255);
    wires[i].width = 2.0f;
}
lnv_canvas_stroke_curves(canvas, wires, 2u);
```

这些功能都按需付体积：没有调用的程序不含它们的着色器。

**画不了的时候**：一个命令出错（数字是 NaN、路径太大、图像已经销毁），只少它自己，其余照画，`lnv_render2d_end` 返回 `LNV_OK`。开发时在结束之前查一次，就不会漏掉：

```c
if (lnv_canvas_error(canvas) != LNV_OK) {
    printf("canvas: %s\n", lnv_context_last_error(ctx));   /* 第一个错误；日志里也有，每种只记一次 */
}
```

没有内存、设备丢失、push 和 pop 对不上时，整张画布不画，`lnv_render2d_end` 返回错误。画布交给别人写的代码（插件、脚本）去画时，用 `lnv_canvas_push_guard` 和 `lnv_canvas_pop_guard` 包起来：里面少写或多写了 pop，外面不受影响。界面已经这样包着每个控件。

## 2.3 系统字体、应用字体与多脚本回退

- **默认系统字体（`fonts = NULL`）**：
  - Windows 使用 DirectWrite（含 `zh-Hans`/`ja` 汉字分流与泰文等 SA 脚本词级断行）；
  - macOS 使用 Core Text（含 `.ttc` 精确面索引、`zh-Hans`/`ja` 汉字分流与 `CFStringTokenizer` SA 词级断行）；
  - Linux 使用 fontconfig（SA 脚本退回按字素簇折行）。
- **自定义应用字体（`LnvFontCollection`）**：
  通过 `lnv_font_collection_create` 加载随应用分发的 TTF/OTF/TTC 字节流；可选择默认叠加系统回退，或设置 `LNV_FONT_COLLECTION_NO_SYSTEM` 获得跨平台完全一致的离线渲染结果（Golden 测试采用此模式）。

## 2.4 段落排版与绘制

```c
LnvTextStyle style;
memset(&style, 0, sizeof(style));
style.font.family = "system-ui";
style.size = 16.0f;
style.lang = "zh-Hans";
style.color = lnv_color8(24, 28, 36, 255);

LnvTextLayoutDesc ld;
memset(&ld, 0, sizeof(ld));
ld.size = (uint32_t)sizeof(ld);
ld.fonts = NULL; /* 使用引擎系统字体 */
ld.text = "Hello Lunivect 你好世界";
ld.text_len = strlen(ld.text);
ld.styles = &style;
ld.style_count = 1u;
ld.max_width = 400.0f;
ld.wrap = LNV_TEXT_WRAP_WORD;

LnvTextLayout *layout = NULL;
if (lnv_text_layout_create(te, &ld, &layout) == LNV_OK) {
    lnv_canvas_draw_text_layout(canvas, layout, lnv_vec2(24.0f, 24.0f));
    lnv_text_layout_destroy(layout);
}
```

关键特性：
- `lnv_text_layout_create` 支持任意工作线程并发调用；光栅化（`lnv_text_rasterize_glyph`）与 `lnv_canvas_draw_text_layout` 在属主线程调用。
- 超过 `96` 物理像素的大字形会自动切换矢量轮廓路径绘制，避免高 DPI 模糊；彩色 Emoji 自动路由到 `RGBA8` 图集（COLRv1 / COLRv0 / CBDT / sbix）。
- 如需自定义片元特效，可基于 `include/lunivect/shaders/render2d_custom.hlsli` 编写 HLSL 并由 `tools/shaderc` 编译为跨后端着色器头文件；调用生成的 `lnv_r2d_custom_shader_<name>(frags, &desc)` 时请用生成的 `LNV_SHADERC_MAX_FORMATS` 声明 `LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS]`（当前为 6 种格式：DXBC/DXIL/SPIR-V/MSL/GLSL ES 300/GLSL 330，请勿写死旧长度 4）。

## 2.5 省略位置、两端对齐与装饰线

**一段文字里换颜色**：`LnvTextLayoutDesc.runs` 给每一段指一个样式。只有颜色和装饰线不同的段不影响字形：连字、阿拉伯文的连写、字间距调整都和单色时一样，在词中间换颜色也不会断开。几个字符合成一个字形时（连字、带附加符号的字母），整个字形用第一个字符的颜色。

除句末省略外，`LnvTextLayoutDesc` 还支持开头省略（`LNV_TEXT_OVERFLOW_ELLIPSIS_START`）、中间省略（`LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE`，适合保留长路径/文件名扩展名）以及段落两端对齐（`LNV_TEXT_ALIGN_JUSTIFY`，仅对自动换行的非末行拉开词间空格与汉字/假名/全角标点间距，不拉开拉丁字母或阿拉伯文连写）。

装饰线支持下划线（`LNV_TEXT_UNDERLINE`）、删除线（`LNV_TEXT_STRIKETHROUGH`）和上划线（`LNV_TEXT_OVERLINE`），样式除实线、点线、粗线外还支持波浪线（`LNV_TEXT_DECORATION_WAVY`）、虚线（`LNV_TEXT_DECORATION_DASHED`）和双线（`LNV_TEXT_DECORATION_DOUBLE`），并可在 `LnvTextStyle` 上设置 `decoration_thickness` 与 `decoration_offset`（`0` 使用字体默认粗细；下划线向下偏移、上划线向上偏移，删除线不受偏移影响）。同一行跨段时波浪线和虚线的相位按行左对齐连续绘制；自定义控件若自己画字形，可调用 `lnv_canvas_draw_text_decorations` 复用同一套绘制实现：

```c
LnvTextStyle style;
LnvTextLayoutDesc ld;
LnvTextLayout *layout = NULL;
memset(&style, 0, sizeof(style));
style.font.family = "system-ui";
style.size = 15.0f;
style.color = lnv_color8(24u, 28u, 36u, 255u);
style.decoration = LNV_TEXT_UNDERLINE;
style.decoration_style = LNV_TEXT_DECORATION_WAVY;
style.decoration_color = lnv_color8(215u, 58u, 73u, 255u);
style.decoration_thickness = 1.5f;
style.decoration_offset = 1.0f;

ld = lnv_text_layout_desc_default();
ld.text = "projects/assets/textures/hero_albedo_4k.png";
ld.text_len = strlen(ld.text);
ld.styles = &style;
ld.style_count = 1u;
ld.max_width = 220.0f;
ld.max_lines = 1u;
ld.wrap = LNV_TEXT_WRAP_NONE;
ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
/* 段落两端对齐改设 ld.align = LNV_TEXT_ALIGN_JUSTIFY 且保留自动换行 */

if (lnv_text_layout_create(te, &ld, &layout) == LNV_OK) {
    lnv_canvas_draw_text_layout(canvas, layout, lnv_vec2(24.0f, 24.0f));
    /* 自绘字形时可只画装饰线；alpha 为 0 表示沿用排版中的装饰线颜色 */
    lnv_canvas_draw_text_decorations(canvas, layout, lnv_vec2(24.0f, 52.0f), lnv_color8(0u, 0u, 0u, 0u));
    lnv_text_layout_destroy(layout);
}
```

- 当后面还有未显示的段落，或 `max_width == 0` 时，`ELLIPSIS_START` / `ELLIPSIS_MIDDLE` 自动退回句末 `ELLIPSIS`，避免让读者误以为已到全文末尾。
- 被省掉的文字在光标、命中与选中时作为一个整体落在 `"…"` 上；选中范围覆盖 `"…"` 时复制得到的仍是完整原文。

## 2.6 文字效果：渐变填充、描边、逐字动画与 `EffectText`

实验性接口（`RFC-0048`）。不调用就不链接，普通的 `Text` 不变大：

1. **画布层（`lunivect/render2d_text.h`、`lunivect/text.h`）**：
   - `lnv_text_layout_piece_count` / `lnv_text_layout_piece` 按阅读顺序把排版拆成不可分割的块（字素簇、连字、阿拉伯等连写词与印度系词保持整块，空白不计入）。
   - `lnv_canvas_draw_text_layout_ex`：整段文字用一支画笔（`fill`：单色或渐变；坐标从排版原点算，emoji 保持原色）；要填图片、图案或别的什么，给 `paint` 一个函数自己画，字从画出来的东西里抠，外描边（`outline`、`outline_width`：画在所有字下面，半透明时相邻两个字的描边不会叠深），逐块回调 `LnvGlyphChangeFn`。画笔是单色时不开图层；渐变和图案要两层。

在 `change` 回调中可以无分配地实现波浪和抖动效果：

```c
#include <math.h>

static void wave_piece(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change)
{
    float phase = *(const float *)user;
    io_change->offset.y += sinf(phase + (float)piece->index * 0.6f) * 6.0f;
}

static void jitter_piece(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change)
{
    uint32_t seed = *(const uint32_t *)user ^ (piece->index * 2654435761u);
    seed ^= seed >> 16;
    io_change->offset.x += ((float)(seed & 0xFFu) / 255.0f - 0.5f) * 4.0f;
    io_change->offset.y += ((float)((seed >> 8) & 0xFFu) / 255.0f - 0.5f) * 4.0f;
}
```

然后把它连同渐变填充与外描边传给 `lnv_canvas_draw_text_layout_ex`：

```c
LnvGradientStop stops[2] = {
    {0.0f, lnv_color8(37, 99, 235, 255)},
    {1.0f, lnv_color8(236, 72, 153, 255)},
};
LnvPaint grad;
memset(&grad, 0, sizeof(grad));
grad.kind = LNV_PAINT_LINEAR_GRADIENT;
grad.p0 = lnv_vec2(0.0f, 0.0f);
grad.p1 = lnv_vec2(240.0f, 0.0f);
grad.stops = stops;
grad.stop_count = 2u;
grad.spread = LNV_GRADIENT_PAD;

LnvPaint outline = lnv_paint_solid(lnv_color8(15, 23, 42, 255));
float phase = 1.2f;
LnvTextDrawDesc desc = lnv_text_draw_desc_default();
desc.fill = &grad;
desc.outline = &outline;
desc.outline_width = 2.0f;
desc.change = wave_piece;
desc.user = &phase;

LnvTextLayout *layout = NULL; /* 由 lnv_text_layout_create 创建 */
if (layout != NULL) {
    lnv_canvas_draw_text_layout_ex(canvas, layout, lnv_vec2(24.0f, 24.0f), &desc);
}
```

2. **控件层（`EffectText`）**：
   - 继承自 `Text`，保留其排版、选中复制和无障碍行为；用 `lnv_ui_register_widget_effect_text` 单独登记（不在 `LNV_WIDGETS_PRO` 里：登记了才占体积）。
   - `textPaint`；`textOutlineWidth`、`textOutlineColor`（可以做动画）；`textReveal`（0–1，可以做动画，不改变布局大小和读屏读到的文字）和 `textRevealMode`：`type` 一块一块出现，`fade` 淡入，`rise` 淡入并升起，`wipe` 按每块的宽度依次扫过去（空格不占时间）；`textRestColor` 是还没出来的部分的颜色，配 `wipe` 就是卡拉 OK。
   - `marquee`：只有一行而且放不下时循环滚动，`marqueeSpeed` 是每秒多少 DIP，`marqueeGap` 是两遍之间的空隙。指针停在上面时停住。减少动画时、`selectable` 为真时不滚，按 `textOverflow` 省略。

## 2.7 画面效果、自己写滤镜、蒙版

实验性接口（`RFC-0052`）。`lunivect/render2d_effects.h` 里有二十二种现成的效果，叫到哪个才链接哪个（Windows 上每个 9 到 20 KB，第一次用到时另加 7.5 KB；不带 Vulkan 的少一半左右）：

![二十种效果](images/render2d-effects.png)

| 从左到右 | |
|---|---|
| 第一行 | `lnv_effect_directional_blur`、`_zoom_blur`、`_spin_blur`、`_progressive_blur`、`_displace` |
| 第二行 | `_wave`、`_ripple`、`_swirl`、`_vignette`、`_chromatic_aberration` |
| 第三行 | `_pixelate`、`_dots`、`_scanlines`、`_glitch`、`_sharpen` |
| 第四行 | `_hsl`、`_convolve`、`_chroma_key`、`_bevel`、`_luminance_to_alpha` |
| 不在图里 | `_legible`、`_magnify`，见下面 |

每个函数返回一个 `LnvFilterOp`，和 `lnv_filter_blur` 这些一样用：放进图层、毛玻璃，或者控件的 `filter`、`backdropFilter`。长度是 DIP，角度是弧度，位置从控件的左上角算起。

```c
#include "lunivect/render2d_effects.h"

LnvFilterOp photo = lnv_effect_vignette(0.7f, 0.4f, 0.6f, lnv_color8(0, 0, 0, 255));
LnvFilterOp glass = lnv_effect_progressive_blur(lnv_vec2(0.0f, 0.0f), lnv_vec2(0.0f, 64.0f), 24.0f, 0.0f);
LnvNode picture = {0u}, title_bar = {0u}; /* 已有的控件 */
LnvValue v = lnv_value_filters(&photo, 1u);
(void)lnv_node_set(ui, picture, LNV_PROP_FILTER, &v);

/* 标题栏下面越往上越糊，下边没有界线 */
v = lnv_value_filters(&glass, 1u);
(void)lnv_node_set(ui, title_bar, LNV_PROP_BACKDROP_FILTER, &v);
```

- **动起来**：第一个强度参数到 0 就是原样，过渡和动画会逐个数插值。`wave`、`ripple` 的 `phase` 随时间加，`glitch` 每秒换几次 `seed`。强度是 0 的步骤会整个省掉，不花时间。
- **照片的边**：层的外面是空的，填满整个框的图片加了模糊或者扭曲，边上会透出背景。加一句 `f.u.custom.flags |= LNV_FILTER_CUSTOM_CLAMP;`，边上的像素就往外重复。
- **代价**：每一步是一遍绘制（`directional`、`zoom`、`spin` 两遍，`progressive` 四遍加四次模糊），和层的大小成正比。

### 看得清字的背景，放大镜

`lnv_effect_legible(text, ground, ratio)` 把和 `text` 对比不够的像素往 `ground` 移，刚好够 `ratio`（WCAG 对比度：正文 4.5，大字和图标 3）就停；本来就够的一个字节也不变。放在模糊后面，背后是什么照片都看得清，又不用盖一层很浓的颜色：

```c
LnvFilterOp readable[2];
LnvNode caption = {0u}; /* 照片上面、白字的说明 */
LnvValue behind;
readable[0] = lnv_filter_blur(12.0f);
readable[1] = lnv_effect_legible(lnv_color8(255, 255, 255, 255), lnv_color8(20, 24, 40, 255), 4.5f);
behind = lnv_value_filters(readable, 2u);
(void)lnv_node_set(ui, caption, LNV_PROP_BACKDROP_FILTER, &behind);
```

- `ground` 自己和 `text` 要够对比，不够时最多就到 `ground`。
- 不模糊就用它，一个个像素各变各的，字会发花。
- `GlassView` 已经自带（[3.18](03-ui-and-themes.md)）。

`lnv_effect_magnify(place, center, radius, zoom)` 是一个圆的放大镜，放大控件背后的画面，越往边上越接近原样。`place` 是看哪里，`center` 是镜子的中心，两个可以不同：手指挡着的字显示在手指上方。位置从镜子的左上角算起：

```c
LnvNode lens = {0u}; /* 84 × 84、圆角 42 的一个节点，跟着手指，在它上方 70 */
LnvFilterOp larger = lnv_effect_magnify(lnv_vec2(42.0f, 112.0f), lnv_vec2(42.0f, 42.0f), 42.0f, 1.8f);
LnvValue lens_filter = lnv_value_filters(&larger, 1u);
(void)lnv_node_set(ui, lens, LNV_PROP_BACKDROP_FILTER, &lens_filter);
```

它放大已经画好的像素，2 倍以内清楚。要更大又清楚的，用 `MirrorView` 把那一块再画一遍（[3.17](03-ui-and-themes.md)）。

### 自己写一个滤镜

一个 `.hlsl` 文件，里面写 `lnv_filter`，返回这个像素的新颜色（sRGB，预乘）。这是热浪：

```hlsl
// haze.hlsl。lnv_param[0]：幅度（DIP）、波长（DIP）、相位
float4 lnv_filter(LnvFilterInput i)
{
    float a = 6.2831853 * i.pos.y / max(lnv_param[0].y, 1.0) + lnv_param[0].z;
    float2 by = float2(sin(a) + 0.5 * sin(2.7 * a + i.pos.x * 0.05), 0.0) * lnv_param[0].x;
    return lnv_source(i.pos + by);
}
```

编译成头文件（要 Windows SDK 里的 fxc，另两个编译器用 `tools/shaderc/fetch_toolchain.py` 装；输出里有全部后端的代码，可以提交进仓库）：

```text
python tools/shaderc/shaderc.py --render2d-filter haze.hlsl --out generated
```

在**一个** `.c` 里包含 `generated/haze.h`，把里面的 `lnv_filter_effect_haze()` 交给 `lnv_filter_custom`：

```c
static LnvFilterOp my_haze(const LnvFilterEffect *effect, float strength, float phase) /* effect：lnv_filter_effect_haze() */
{
    float p[3];
    p[0] = strength;
    p[1] = 40.0f;
    p[2] = phase;
    return lnv_filter_custom(effect, 1.5f * strength, p, 3u); /* 往旁边最多看 1.5 倍幅度那么远 */
}
```

- 能用的都列在 `include/lunivect/shaders/render2d_filter.hlsli` 开头：`lnv_source`（原图）、`lnv_blurred`（模糊过的，`blur` 说 sigma 是多少）、`lnv_texture`（另给的一张图）、`i.rect`（控件的框）、`i.px`（一个 DIP 多少像素）。
- **`outset` 要说实话**：着色器往旁边看多远就写多远（最多 256 DIP）。看得更远会读到空的；哪里都可能看的，加 `LNV_FILTER_CUSTOM_WHOLE`。
- 参数在循环里取时，不要写 `lnv_param[i][j]`（`j` 是变量）：有的安卓显卡驱动读出来是 0。先取整个 `float4`，再用 `?:` 选。
- 界面不动时不重画，所以没有“时间”：会动的效果用一个参数当相位，由应用或动画去改它。
- 想用在过渡里，就让 `params` 全是 0 时原样输出。
- 窗口用了广色域或 HDR（`LnvWindowDesc.color`）时，读到的颜色可能小于 0（sRGB 没有的颜色）或大于 1（比白还亮），透明度还是 0..1。只在公式需要时才 `saturate`，不然这些颜色会丢。

### 蒙版

没有单独的蒙版接口，用图层和混合模式拼。先画内容，再在同一层里推一层蒙版：

```c
LnvCanvasLayer content = lnv_canvas_layer_default(), mask = lnv_canvas_layer_default();
LnvFilterOp soft = lnv_filter_blur(6.0f);
LnvPaint sky = lnv_paint_solid(lnv_color8(60, 120, 240, 255)), white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
content.bounds = mask.bounds = lnv_rect(0.0f, 0.0f, 200.0f, 120.0f);
mask.blend = LNV_CANVAS_BLEND_DST_IN; /* 只留下蒙版盖住的 */
mask.filters = &soft;                 /* 羽化 */
mask.filter_count = 1u;
lnv_canvas_push_layer(canvas, &content);
lnv_canvas_fill_rect(canvas, content.bounds, &sky);
lnv_canvas_push_blend_layer(canvas, &mask);
lnv_canvas_fill_ellipse(canvas, lnv_rect(40.0f, 20.0f, 120.0f, 80.0f), &white);
lnv_canvas_pop(canvas);
lnv_canvas_pop(canvas);
```

| 要什么 | 怎么做 |
|---|---|
| 挖掉一块 | `LNV_CANVAS_BLEND_DST_OUT` |
| 几个形状合在一起（并集） | 都画进蒙版那一层 |
| 只要重叠的地方（交集） | 蒙版那一层里再推一层 `DST_IN` |
| 不要重叠的地方 | 蒙版那一层里再推一层 `XOR` |
| 按亮度遮，白的留下、黑的去掉 | 蒙版的滤镜加 `lnv_effect_luminance_to_alpha()` |
| 用图片或文字当蒙版 | 画进蒙版那一层的是图片或文字 |

### Photoshop、Figma 里的图层样式

照这个次序放进一串 `filters`：

| 样式 | 用什么 |
|---|---|
| 斜面和浮雕 | `lnv_effect_bevel` |
| 内阴影、内发光 | `lnv_filter_inner_shadow`（内发光：偏移是 0，亮的颜色） |
| 色相饱和度、双色调 | `lnv_effect_hsl`、`lnv_filter_duotone` |
| 颜色叠加、渐变叠加、图案叠加 | 在同一层里用 `LNV_CANVAS_BLEND_SRC_ATOP` 再画一个矩形，不用滤镜 |
| 描边 | `lnv_filter_outline` |
| 外发光、投影 | `lnv_filter_drop_shadow`（外发光：偏移是 0，`intensity` 大于 1 更亮） |
| 辉光 | `lnv_filter_bloom` |

### 常见的光效

| 效果 | 怎么拼 |
|---|---|
| 流光边框 | `lnv_canvas_stroke_shape`，画笔是 `LNV_PAINT_CONIC_GRADIENT`，每帧转动画笔的 `transform`；再描一遍粗的，放在带 `lnv_filter_blur` 的层里垫在下面 |
| 跟着鼠标的聚光 | 卡片上盖一个 `LNV_PAINT_RADIAL_GRADIENT`，圆心是鼠标的位置，从半透明的白到全透明，用 `ADD` 混合 |
| 霓虹字 | `EffectText` 加描边，`filter` 是 `lnv_filter_bloom(16, 2)` |
| 新拟态（软的凸起） | 两个 `boxShadow`：左上亮、右下暗，背景和页面同色；按下去时都换成 `inset` |

## 2.8 倾斜和弯曲的图层

实验性接口（`RFC-0053`）。`lnv_canvas_push_warp_layer` 和普通图层一样用，画完以后先弯一下再贴到画布上：

![倾斜、拉四角和飘动的旗子](images/render2d-warp.png)

```c
/* 绕中心转 40 度，眼睛在 600 DIP 以外 */
LnvCanvasLayer sheet = lnv_canvas_layer_default();
LnvCanvasWarp warp = lnv_canvas_warp_default();
LnvPaint blue = lnv_paint_solid(lnv_color8(60, 120, 240, 255));
LnvMat4 m = lnv_mat4_tilt(lnv_vec2(100.0f, 60.0f), 0.0f, 0.7f, 600.0f);
sheet.bounds = lnv_rect(0.0f, 0.0f, 200.0f, 120.0f); /* 一定要写，外面的不画 */
warp.matrix = &m;
lnv_canvas_push_warp_layer(canvas, &sheet, &warp);
lnv_canvas_fill_rounded_rect(canvas, sheet.bounds, lnv_corner_radii(12.0f), &blue);
lnv_canvas_pop(canvas);
```

| 要什么 | 怎么做 |
|---|---|
| 把四个角拉到任意位置（贴到照片里的屏幕上） | `lnv_mat4_from_corners` 算出 `matrix`；四个点不是凸的时返回假 |
| 飘动的旗子、鼓起来、像果冻一样 | `points`：给一张网，每个点写它要去的位置；要圆滑就多给几个点，每个方向最多 33 个 |
| 从背面看时不画 | `flags = LNV_CANVAS_WARP_HIDE_BACK` |

- `layer->filters`（阴影、模糊）跟着一起歪；`opacity` 和 `blend` 在歪了以后。
- 按看得见的最大处画，最多是画布的两倍，所以放大的一边也清楚；边是柔的。
- 界面里的卡片用控件 `TiltView`（[3.17](03-ui-and-themes.md)），点击、焦点和读屏它都管。

下一步：[3. UI 控件、主题与无障碍](03-ui-and-themes.md)。
