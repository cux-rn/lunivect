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

## 2.2 系统字体、应用字体与多脚本回退

- **默认系统字体（`fonts = NULL`）**：
  - Windows 使用 DirectWrite（含 `zh-Hans`/`ja` 汉字分流与泰文等 SA 脚本词级断行）；
  - macOS 使用 Core Text（含 `.ttc` 精确面索引、`zh-Hans`/`ja` 汉字分流与 `CFStringTokenizer` SA 词级断行）；
  - Linux 使用 fontconfig（SA 脚本退回按字素簇折行）。
- **自定义应用字体（`LnvFontCollection`）**：
  通过 `lnv_font_collection_create` 加载随应用分发的 TTF/OTF/TTC 字节流；可选择默认叠加系统回退，或设置 `LNV_FONT_COLLECTION_NO_SYSTEM` 获得跨平台完全一致的离线渲染结果（Golden 测试采用此模式）。

## 2.3 段落排版与绘制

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

下一步：[3. UI 控件、主题与无障碍](03-ui-and-themes.md)。
