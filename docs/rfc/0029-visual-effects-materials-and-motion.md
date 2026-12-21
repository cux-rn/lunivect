# RFC-0029 · 视觉效果、材质与动效补齐

- **状态**：Draft（待 Claude 审定；**接受前不编写任何实现代码**）
- **任务**：`T6-RFC-03`（Phase 6，覆盖 1.0 视觉效果/材质/动效主线）
- **起草**：Neon（2026-12-21）
- **审定**：待 Claude 审定（开放问题见 §11）
- **输入**：`RFC-0007`（Render2D API，§7 修订）、`RFC-0010`、`RFC-0011`、`RFC-0015`、`RFC-0016`、`RFC-0021`（ABI 尾部扩展）、`RFC-0022`、`RFC-0025`、`RFC-0026`、`RFC-0027`、`docs/architecture/04-modules.md`、`07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`

---

## 0. 背景、现状核对与模块边界

### 0.1 目标与文档结构约定

本 RFC 覆盖设计稿与现代桌面/移动 UI 所需的模糊、阴影、光效、毛玻璃、液态玻璃、混合模式、色彩空间、描边与文字效果、2D/3D 变换、粒子、窗口级材质、无障碍退化、动效过渡以及 Lottie 子集播放等能力，并提供受控的“自定义图层滤镜”兜底出口，确保开发者无需修改框架即可实现长尾效果。

为便于后续依据完整效果清单按项增量补充而不破坏章节引用，正文按能力域模块化编号（§2–§10）。文中全部新增公共符号初始标注 `@stability experimental`；对既有 `stable` 结构体的扩展（`LnvCanvasLayer`、`LnvSystemPrefs`、`LnvGpuSwapchainDesc`、`LnvTextStyle` 等）一律严格遵守 `RFC-0021` §4.2 尾部 `size` 追加规则，数组元素结构体不带 `size`。

### 0.2 仓库现状核对（基准 `origin/main` `7d6cf749f`）

以下事实均已在当前代码库中逐文件核对：

| 领域 | 现有代码位置 | 当前真实状态 |
| :--- | :--- | :--- |
| Render2D 图层与提前渲染 | `docs/rfc/0007-render2d-api.md:315-370`、`src/render2d/render2d.c:1495-1560` | 图层按 `sort_key` 深度优先提前渲染离屏 pass；明文假设“不读取背景”。 |
| Render2D 自定义着色器 | `src/render2d/render2d.c:277,1544`、`tools/shaderc/shaderc.py:686-949` | 已有 `lnv_canvas_draw_custom` 与 `render2d_custom.hlsli`；`shaderc.py` 已支持 GLSL ES 300 / 330 输出（`compile_glsl`），但新滤镜采样模式仍需核对并补齐 GLES3 管线接线。 |
| Render2D 采样器与 mipmap | `src/render2d/render2d.c:1095-1102` | 默认 `smp_linear` 设 `mip_filter = LNV_GPU_FILTER_NEAREST`；无三线性采样器与离屏子树 mipmap 链生成，也无子树离屏纹理源（Opus 工作包 E 需求）。 |
| 路径工具 | `include/lunivect/core/path.h:1-43` | 仅定义 `LnvPathVerb`、`LnvPathData` 与 `lnv_path_validate`；无布尔运算、偏移、描边转路径、化简与弧长查询。 |
| 文字装饰 | `include/lunivect/text.h:148-167` | 仅 `LNV_TEXT_UNDERLINE` / `STRIKETHROUGH` 与 `SOLID` / `DOTTED` / `THICK`（无波浪线、虚线、双线、上划线、独立粗细与偏移）。 |
| 图像解码 | `include/lunivect/image.h:87-96` | 仅支持 PNG 与 JPEG（APNG 仅解第一帧）；不支持 GIF 与动画 WebP。 |
| GPU 透明与 HDR | `include/lunivect/gpu.h:214`、`src/gpu/vulkan/vulkan.c:2820`、`src/gpu/d3d11/d3d11.c:2471`、`src/gpu/d3d12/d3d12.c:3756` | 有 `bool hdr_output`；但交换链均为不透明（Vulkan 选 `OPAQUE`，D3D 选 `UNSPECIFIED`），无 DirectComposition 或透明交换链 API。 |
| 系统偏好与触觉 | `include/lunivect/platform.h:82-103,542` | `LnvSystemPrefs` 已有高对比度、减少动画、强调色；**无**减少透明效果字段。平台层已有 `LnvHapticKind`。 |
| 动画驱动与减少动画 | `include/lunivect/animation.h:43,404,412`、`src/ui/ui_anim.c:448` | 已有 `steps` 缓动与 `lnv_anim_driver_set_reduced_motion`；无 `linear()` 分段线性缓动。**`ui_anim.c:448` 在减少动画时直接取消/0 ms 瞬跳风格过渡**（决策 I 予以修订）。 |
| 渲染线程 | `docs/architecture/08-threading.md:1-45` | `LNV_APP_RENDER_THREAD` 仍为未启用的可选项（“Phase 2 后评估”）。 |
| 吸顶与 3D 嵌入视图 | `include/lunivect/`、`metadata/widgets/` | 无通用 `sticky` 定位（仅 `TableView` 内部表头粘滞）；无 UI 嵌入 `Render3D` 场景控件。 |

### 0.3 模块归属与依赖边约束

| 模块 | 新增/扩展内容 | 新运行时依赖 |
| :--- | :--- | :--- |
| `Lunivect::Core` | 连续曲率圆角参数、Oklab/OKLCH 色彩运算、`core/path_ops.h`（#57，见 §2.3 & OQ-7） | 无 |
| `Lunivect::GPU` | `LnvGpuSwapchainDesc` 尾扩展透明交换链 `alpha_mode`（见 §7.1 & OQ-3） | 无 |
| `Lunivect::Render2D` | 图层滤镜链、背景滤镜、玻璃、辉光、混合模式/Porter-Duff、描边增强、渐变/图案填充、3D 变换、2D 粒子、内置效果库、自定义滤镜模式 | 无 |
| `Lunivect::Text` | `text.h` 装饰扩展、逐字形/字簇排版矩形与绘制回调 | 无 |
| `Lunivect::Image`（建议，见 OQ-7） | 动图增量解码（GIF/APNG/动画 WebP，#44） | 无（纯 C17 内部实现） |
| `Lunivect::Animation` | FLIP 辅助、`stagger`、路径运动、最短弧插值、平滑追踪、物理衰减、`linear()` 缓动 | 无 |
| `Lunivect::Platform` | `lnv_platform_window_set_backdrop_material`、`LnvSystemPrefs.reduced_transparency` | 仅系统原生框架（按平台条件编译） |
| `Lunivect::UI` / `Layout` | 节点效果属性、主题令牌、默认材质风格、微动效、过渡预设、吸顶（#66）、`Render3D` 嵌入节点（#61） | 无（`Render3D` 嵌入按构建开关可选） |
| `Lunivect::Ext::Lottie` | 可选 C17 Lottie 子集播放模块（通过 Render2D 绘制） | 无 |
| `Lunivect::Ext::Svg` | 静态 SVG 子集导入（另开独立 RFC，本 RFC 仅定边界） | 无 |
| 工具链 `tools/` | 设计令牌导入 CLI（DTCG / Figma Variables JSON → 主题产物，#30） | 无运行时依赖 |

---

## 1. 已定架构决策（A–L，2026-12-21 Claude 定案）

本节记录已拍板的结论，后续章节直接按此展开设计，不在 §11 重复列为开放问题：

- **A. 模糊算法**：小半径（σ ≤ 6 px）用两遍分离高斯；大半径用 dual-Kawase 降采样金字塔。中间纹理用 `RGBA8_UNORM`（阴影/发光掩膜用 `R8_UNORM`）；移动端中间附件使用 `DONT_CARE` 加载/存储，GLES 上调用 `glInvalidateFramebuffer`。
- **B. 背景滤镜**：延迟切分渲染通道（遇到背景区域才结束当前通道，有 MSAA 先 resolve），只拷贝外接矩形并按模糊半径外扩防黑边；同层互不重叠区域分组共享快照；重叠区域按绘制序分pass；遵循 W3C Filter Effects Level 2 **Backdrop Root** 语义；背后内容与区域未变时复用上一帧缓存。文档写明淡入淡出玻璃应动画化透明度而非模糊半径（半径动画允许但代价高）。
- **C. 液态玻璃留 1.0**：紧接背景滤镜与毛玻璃之后实现；采用形状 SDF（含平滑圆角）解析求斜面法线，不用法线贴图；支持斜面宽度、曲率指数、折射强度、折返开关、色散、预模糊、高光/边缘光与自适应着色（目标 WCAG 4.5:1）；低端降级（关色散、降倍率）；减少透明效果时退回不透明底色加静态边框；使用指引限定为浮动导航层。
- **D. 阴影与发光**：圆角矩形走解析快路径（无离屏，补内阴影、扩展与多层）；任意形状用 `R8` 单通道掩膜降采样模糊，按 `(形状哈希, 缩放, σ)` 缓存；内阴影/内发光复用反转掩膜。
- **E. 颜色矩阵**：采用 W3C `feColorMatrix` 亮度权重（`0.213 / 0.715 / 0.072`）及 CSS 亮度/对比度/饱和度/色相旋转定义；运算前解预乘、运算后重新预乘并截断。单图元内联着色器计算，子树级才走离屏图层。
- **F. 辉光（Bloom）留 1.0**：默认**选择性辉光**（仅声明发光的节点/图元绘制进半分辨率发光缓冲，避免误伤普通白字），允许强度 `> 1.0`（`RGBA16_FLOAT`，GLES3 不支持浮点渲染目标时退回 `RGBA8` + 强度编码）；可选按亮度阈值模式；算法为 Jimenez SIGGRAPH 2014 多级金字塔（13-tap 降采样 + 首级防闪烁加权 + 3×3 tent 升采样叠加 + 加色回混）。“减少透明效果”不影响辉光，“减少动画”仅影响辉光动画。
- **G. 窗口材质平台约束**：Windows 需 Win11 22621+、`WS_EX_NOREDIRECTIONBITMAP` + DirectComposition + `DXGI_ALPHA_MODE_PREMULTIPLIED` 交换链 + `DwmExtendFrameIntoClientArea`（Vulkan Windows 报告不支持）；macOS/iOS 用 `NSVisualEffectView`/`UIVisualEffectView` 配 `CAMetalLayer.isOpaque = NO`（macOS 26+ 探测 `NSGlassEffectView`）；Android 12+ 用 `setBackgroundBlurRadius` / `FLAG_BLUR_BEHIND` 并必须监听 `addCrossWindowBlurEnabledListener`；Linux Wayland 优先 `ext-background-effect-v1`、退回 `org_kde_kwin_blur`，X11 不支持。
- **H. 减少透明效果查询**：Windows 读 `HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize\EnableTransparency` 并监听 `WM_SETTINGCHANGE`；macOS 用 `accessibilityDisplayShouldReduceTransparency` 及变更通知；iOS 用 `UIAccessibility.isReduceTransparencyEnabled` 及通知；Android 与 Linux 无对应开关，known 位不置（Android 跨窗口模糊开关仅影响窗口材质）。
- **I. 减少动画退化**：大幅位移、缩放、视差、弹簧过冲、共享元素与变形改为约 150 ms 淡入淡出或直达终态，**禁止 0 ms 瞬跳**（修订当前 `src/ui/ui_anim.c:448` 行为）；循环/装饰动画与装饰 Lottie 停在静态帧，表达进度的指示器保留。
- **J. 动效实现要点**：隐式布局动画用 FLIP（只改变换与透明度，父缩放时子做反向补偿）；退场动画期间节点处于“退场保留”态（继续绘制，但不命中、不聚焦、不在无障碍树，见 §8.2）；共享元素用顶层飞行覆盖层；布局属性默认使用可打断/可重定向弹簧。
- **K. 形状变形**：1.0 内置圆角矩形与圆之间的 SDF 圆角半径插值（零顶点开销）；参数化圆角多边形变形放 1.0 还是 1.1 见 OQ-4；任意 SVG 路径自动变形放 1.x。
- **L. Lottie 留 1.0**：自研纯 C17 子集模块 `Lunivect::Ext::Lottie`，经 Render2D 绘制以便进入全后端 Golden；明确拒绝不支持特性并报告层位置；严格溢出检查、硬上限与 `fuzz_lottie`。

---

## 2. Core 基础：平滑圆角、感知色彩空间与路径运算

### 2.1 平滑圆角 / 连续曲率圆角（#10）

在 `LnvCornerRadii` 旁提供带连续曲率系数 `smoothing`（`0.0` = 标准圆弧圆角，`0.6` ≈ iOS/Figma 连续曲率风格，`[0.0, 1.0]`）的扩展结构（不改动 `stable` `LnvCornerRadii` 内存布局）：

```c
/**
 * Per-corner radii with optional continuous-curvature smoothing (RFC-0029 §2.1).
 * @stability experimental
 */
typedef struct LnvSquircleRadii {
    LnvCornerRadii radii;
    float smoothing;        /* [0.0f, 1.0f]; 0 = circular arc, ~0.6 = iOS-style squircle */
} LnvSquircleRadii;
```

裁剪、填色、描边、解析内外阴影、背景滤镜与液态玻璃共用同一套解析 SDF（或等效三次贝塞尔角点轮廓生成器），确保圆角边缘严丝合缝。

### 2.2 感知色彩空间与运算 API（#51）

新增 `include/lunivect/core/color_ops.h`（`@stability experimental`），所有函数 `@thread any`、`@ownership` 纯值操作、无堆分配：

```c
typedef struct LnvOklab { float L, a, b, alpha; } LnvOklab;
typedef struct LnvOklch { float L, C, h_deg, alpha; } LnvOklch;

LNV_API LnvOklab  lnv_color_to_oklab(LnvColor8 c);
LNV_API LnvColor8 lnv_oklab_to_color(LnvOklab lab);
LNV_API LnvOklch  lnv_color_to_oklch(LnvColor8 c);
LNV_API LnvColor8 lnv_oklch_to_color(LnvOklch lch);

/** Perceptual mix in Oklab/OKLCH (analogous to CSS color-mix). t clamped to [0, 1]. */
LNV_API LnvColor8 lnv_color_mix_oklab(LnvColor8 a, LnvColor8 b, float t);
LNV_API LnvColor8 lnv_color_mix_oklch(LnvColor8 a, LnvColor8 b, float t, bool shorter_hue);

/** Lighten/darken in OKLCH lightness; returns clamped sRGB. */
LNV_API LnvColor8 lnv_color_adjust_lightness(LnvColor8 c, float delta_l);

/** WCAG 2.x relative luminance contrast ratio in [1.0f, 21.0f]. */
LNV_API float lnv_color_contrast_ratio(LnvColor8 fg, LnvColor8 bg);

/** Generate Material 3-style HCT tonal palette (13 standard tones: 0,10,20,30,40,50,60,70,80,90,95,99,100). */
typedef struct LnvTonalPalette {
    LnvColor8 tones[13];
} LnvTonalPalette;
LNV_API LnvResult lnv_color_hct_palette_from_seed(LnvColor8 seed, LnvTonalPalette *out_palette);
```

渐变色空间枚举（供 §5.3 使用）：`LNV_GRADIENT_SPACE_SRGB`（默认兼容既有行为）、`LNV_GRADIENT_SPACE_LINEAR`、`LNV_GRADIENT_SPACE_OKLAB`、`LNV_GRADIENT_SPACE_OKLCH`。

### 2.3 路径运算模块（#57，归 `Lunivect::Core`，见 OQ-7）

新增 `include/lunivect/core/path_ops.h`（`@stability experimental`），提供 SVG 导入、Lottie Merge Paths（未来扩展）、沿路径运动（#45）与矢量工具共用的基础几何运算：

- **布尔运算**：`LNV_PATH_BOOL_UNION` / `DIFF` / `INTERSECT` / `XOR`（`lnv_path_boolean`）；
- **偏移与描边转路径**：`lnv_path_offset`（向内/向外等距偏移）、`lnv_path_stroke_to_outline`（对齐/端点/拐角/虚线）；
- **化简与弧长采样**：`lnv_path_simplify`（道格拉斯-普克或曲线拟合，带容差）、`lnv_path_measure_length`、`lnv_path_sample_at_distance`（返回位置与单位切线向量，供 #45 沿路径运动及切线朝向使用）。
- **硬上限与错误**：输入 `verb_count <= 65536`、`point_count <= 262144`、输出节点上限 `524288`（超限返回 `LNV_ERR_LIMIT_EXCEEDED`）；所有尺寸计算走 `lnv_mul_overflow_size` / `lnv_add_overflow_size`；`lnv_path_validate` 失败返回 `LNV_ERR_INVALID_ARGUMENT`；OOM 返回 `LNV_ERR_OUT_OF_MEMORY`。`@thread any`，调用方拥有输出数组并通过 `lnv_path_owned_free` 释放。

---

## 3. Render2D 图层滤镜链、样式、光效与内置效果库

### 3.1 `LnvCanvasLayer` 尾部扩展（RFC-0021 §4.2）

在既有 `LnvCanvasLayer` 末尾按 `size` 门禁追加字段（既有调用方 `size` 较小则所有新字段取零值默认，保持 100% 向后兼容）：

```c
#define LNV_CANVAS_MAX_LAYER_FILTERS 16u
#define LNV_FILTER_MAX_SIGMA_PX      64.0f
#define LNV_FILTER_MAX_KERNEL_DIM    7u
#define LNV_LUT3D_MAX_DIM            65u
#define LNV_LUT3D_MAX_FILE_BYTES     (16u * 1024u * 1024u)

typedef struct LnvLayerFilterChain {
    const struct LnvFilterOp *ops;    /* borrowed for the push_layer call */
    uint32_t count;                   /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
} LnvLayerFilterChain;

/* Appended tail fields on LnvCanvasLayer (guarded by layer->size):
 *   const LnvLayerFilterChain *filters;         // NULL = none (#1, #34-#37, #40, #49, #50, #55)
 *   const struct LnvBloomDesc *bloom;           // NULL = none (Decision F, #4, #33)
 *   const struct LnvLayerMaskDesc *masks;       // NULL = none (#1, #15, #53)
 *   uint32_t mask_count;                        // 0..8
 *   uint64_t feedback_key;                      // 0 = none; persistent trail key (#41)
 *   float feedback_decay;                       // [0, 1); retention factor per frame (#41)
 *   const struct LnvMat4 *transform3d;          // NULL = 2D; 4x4 perspective transform (#17, #61)
 *   uint32_t flags3d;                           // PRESERVE_3D | BACKFACE_HIDDEN (#61)
 *   const struct LnvMeshWarpDesc *mesh_warp;    // NULL = none (#54)
 */
```

### 3.2 统一滤镜操作 `LnvFilterOp`

所有数组元素结构均不带 `size`（RFC-0021 §3 第 ③ 类），显式保留扩展位。`@stability experimental`：

- **模糊族**：
  - `LNV_FILTER_GAUSSIAN_BLUR`（A）：`sigma_x`, `sigma_y`（`[0, 64]` px），`tile_mode`（`CLAMP` / `REPEAT` / `MIRROR` / `DECAL`，#40）；σ ≤ 6 px 走两遍分离高斯，σ > 6 px 走 dual-Kawase 金字塔。
  - `LNV_FILTER_DIRECTIONAL_BLUR`（#34）：`angle_rad`, `radius_px`。
  - `LNV_FILTER_RADIAL_BLUR`（#34）：`center`, `strength`, `mode`（`ZOOM` / `SPIN`）。
  - `LNV_FILTER_PROGRESSIVE_BLUR`（#35）：`max_sigma_px`，`mask_gradient`（线性/径向/自定义 R8 蒙版）控制局部模糊强度（图层与背景滤镜均支持）。
- **阴影与发光族**（D）：
  - `LNV_FILTER_DROP_SHADOW` / `LNV_FILTER_INNER_SHADOW`：`offset_x/y`, `blur_sigma`, `spread_px`, `color`（RGBAf，允许强度 > 1 供 HDR 发光）。
  - `LNV_FILTER_OUTER_GLOW` / `LNV_FILTER_INNER_GLOW`：支持与加色混合组合；任意形状用 `R8` 单通道掩膜按 `(形状哈希, scale, σ)` 缓存，内阴影/内发光复用反转掩膜。
- **色彩与色调族**（E, #37, #40, #50）：
  - `LNV_FILTER_COLOR_MATRIX`：`float m[20]`（4×5 W3C `feColorMatrix`，亮度权重 `0.213 / 0.715 / 0.072`；前解预乘、后重预乘截断）。
  - `LNV_FILTER_HSL_ADJUST`（#40）：`hue_deg`, `saturation`, `lightness`（非线性，颜色矩阵无法替代）。
  - `LNV_FILTER_TONE_CURVE`（#37）：色阶（in/out min/max + gamma）、按通道 1D LUT（256 项）、`colorize`（着色）、`alpha_threshold`（阈值蒙版，供 #65 粘液融合共用）。
  - `LNV_FILTER_COLOR_EXT`（#50）：棕褐色（sepia）、自然饱和度（vibrance）、曝光（exposure）、色温/色调（temperature/tint）、通道混合器（channel mixer）、色调分离（posterize）、双色调/三色调（duotone/tritone）、反相（invert）。
  - `LNV_FILTER_LUT3D`（#37）：`.cube` 解析后上传 3D 纹理（维度 `2..65`，文件上限 `16 MiB`）；解析器独立归属 `src/render2d/` 或 `src/ext/` 并配 `fuzz_cube_lut`（禁止越界与 NaN/Inf）。
- **形态学、轮廓、置换、卷积与噪点**（#14, #36, #40, #55）：
  - `LNV_FILTER_MORPHOLOGY`（`DILATE` / `ERODE`，半径 `0..16` px）；
  - `LNV_FILTER_ALPHA_OUTLINE`（按 alpha 生成任意形状外描边/内描边）；
  - `LNV_FILTER_DISPLACEMENT`（置换贴图纹理 + X/Y 幅度）；
  - `LNV_FILTER_CONVOLUTION`（通用 `3×3` / `5×5` / `7×7` 卷积核 + 预设：边缘检测、浮雕、锐化）；
  - `LNV_FILTER_NOISE_GRAIN`（固定种子确定性单色/彩色胶片颗粒，强度/尺度/种子，Golden 可复现）。
- **Photoshop 图层样式与光照**（#49）：
  - 提供便捷聚合结构 `LnvLayerStyle`，按设计师熟悉顺序组合：投影、内阴影、外发光、内发光、斜面和浮雕（`BEVEL_EMBOSS`：由 alpha 生成高度场，再做漫反射/高光光照，对应 SVG `feDiffuseLighting`/`feSpecularLighting`）、光泽（`SATIN`）、颜色/渐变/图案叠加、描边；内部编译为对应 `LnvFilterOp` 序列，无冗余抽象。
- **自定义图层滤镜**（#31，兜底出口）：
  - 新增 `LNV_FILTER_CUSTOM`：`shader`（`LnvRender2DFilterShader`）、`outset_px`（声明采样外扩，框架按此扩增离屏尺寸）、`uniforms`（最大 256 B，内置 `time_ns`、`layer_size_px`、`pointer_pos_dp` 等）。
  - 复用 `tools/shaderc` 与 `render2d_custom.hlsli`（新增 `--render2d-filter` 模板）；**安全边界：仅采样当前图层自身离屏纹理，严格禁止读背景**。
  - GLES3 核对：`tools/shaderc/shaderc.py` 已输出 GLSL ES 300 / 330；实现时须同步补齐 `src/gpu/gles3` 与 `src/render2d/render2d.c` 对滤镜采样槽的绑定及 GLES3 测试。

### 3.3 亮度蒙版与布尔复合蒙版（#53）

`LnvLayerMaskDesc` 支持：
- `source`：`ALPHA`（默认）或 `LUMINANCE`（亮度蒙版，对齐 AE/Lottie 轨道遮罩）或 `GRADIENT`（#15 渐隐边缘）；
- `composite_op`（多层蒙版 1..8）：`UNION`（默认）/ `DIFF` / `INTERSECT` / `XOR`（对齐 CSS `mask-composite`）；
- `feather_px`：矢量解析羽化（#56），沿圆角/路径边缘直接计算解析软边，避免大量柔边图元走离屏模糊。

### 3.4 辉光（Bloom，决策 F / #4 / #33）

```c
typedef uint32_t LnvBloomMode;
#define LNV_BLOOM_SELECTIVE 0u   /* default: only nodes/primitives with emissive > 0 */
#define LNV_BLOOM_THRESHOLD 1u   /* luminance threshold over layer/canvas (games/creative) */

typedef struct LnvBloomDesc {
    LnvBloomMode mode;
    float intensity;             /* >= 0; may exceed 1.0 for HDR/EDR headroom (#33) */
    float threshold;             /* used in LNV_BLOOM_THRESHOLD (linear luminance) */
    float soft_knee;             /* [0, 1] smooth transition */
    uint32_t levels;             /* 1..7 mip pyramid levels (mobile may clamp to 4..5) */
    LnvColorF tint;              /* linear RGBA float; RGB may exceed 1.0 for HDR */
    uint32_t flags;
} LnvBloomDesc;
```

实现步骤：
1. 默认选择性模式将标记了发光强度（`emissive_color` 浮点强度允许 `> 1.0`）的图元绘制进半分辨率 `RGBA16_FLOAT` 缓冲（GLES3 无浮点渲染目标时退回 `RGBA8_UNORM` + 固定比例强度编码，如最大 4.0× 归一化）；
2. Jimenez SIGGRAPH 2014 13-tap 降采样（首级含 Karis 防闪烁加权）生成金字塔，再以 3×3 tent 滤波器逐级升采样相加；
3. 按加色混合（`LNV_BLEND_ADD`）回混到目标缓冲；
4. 与 §4 背景滤镜共用纹理池与设备丢失重建逻辑；为未来 EDR/HDR 输出（#25/#33）预留 `LnvColorF`（强度 > 1.0 不被公共接口提前截断）。

### 3.5 帧反馈（#41）、网格扭曲（#54）与粘液融合（#65）

- **帧反馈**：以 `feedback_key` 标识跨帧持久离屏纹理（每帧上限 4 个、总显存上限 32 MiB，超限返回 `LNV_ERR_LIMIT_EXCEEDED`），将上一帧结果乘以 `feedback_decay` 与本帧合成，用于频谱拖尾与光迹。设备丢失或尺寸变更时清空重建。
- **网格扭曲**：`LnvMeshWarpDesc` 支持最大 `32×32` 控制点双三次/双线性网格（四角定位 corner pin、膨胀、球面化、液化）；提供**翻页卷曲**（page curl）参数化预设。
- **粘液融合（metaball）**：组合模糊 + `alpha_threshold`（§3.2）或 SDF smooth-min，提供共用预设（同时供 OQ-2 的多玻璃融合复用）。

### 3.6 内置效果库与光效预设（#32, #42）

全部内置效果通过 §3.2 `LNV_FILTER_CUSTOM`（框架自带 `shaderc` 预编译着色器）实现，各自提供参数结构体、文档与 Golden：

- **内置画面效果（#42）**：暗角（vignette）、色差（chromatic aberration）、像素化（pixelate）、胶片颗粒（film grain）、波浪（wave）、水面涟漪（ripple）、雾（fog）、故障风（glitch）、CRT 扫描线（scanline）、LED 点阵（LED matrix）。
- **常用光效预设（#32）**：流光边框（旋转圆锥渐变 + 外发光）、光标聚光（卡片表面/边框随指针高光）、霓虹文字/线条（描边 + 辉光）、新拟态（亮暗双外阴影 + 内阴影）、发光粒子（§6.2 + 加色 + 辉光）、呼吸/脉冲光（发光强度周期动画，遵守“减少动画”）。

### 3.7 UI 子树离屏纹理源（Opus 工作包 E）

为需要把任意 UI 子树（如播放器封面、歌词卡片、动态缩略图或自定义 shader 输入）捕捉为可采样纹理的效果提供统一原语（类似 `ShaderEffectSource` / `Layer.enabled`），与 §4.2 共享离屏纹理池与设备丢失重建生命周期：

```c
typedef uint32_t LnvSubtreeTextureRefresh;
#define LNV_SUBTREE_TEX_LIVE   0u   /* re-render whenever the source subtree is dirty */
#define LNV_SUBTREE_TEX_MANUAL 1u   /* render once and only refresh on explicit invalidate */

typedef struct LnvSubtreeTextureDesc {
    uint32_t size;                        /* = sizeof(LnvSubtreeTextureDesc) */
    uint32_t width_px;                    /* 0 = follow source layout size * scale */
    uint32_t height_px;                   /* clamped to [1, min(caps.max_texture_2d, 4096)] */
    bool     generate_mipmaps;            /* generate full mip chain for minification/blur */
    bool     trilinear_filter;            /* sample with mip_filter = LINEAR (needs mipmaps) */
    bool     hide_source;                 /* suppress drawing source in its original slot */
    LnvSubtreeTextureRefresh refresh_mode;/* LIVE or MANUAL */
    uint32_t flags;                       /* reserved, must be 0 */
} LnvSubtreeTextureDesc;
```

关键契约：
- **像素尺寸与显存上限**：`width_px`/`height_px` 为物理像素尺寸；超过硬件 `max_texture_2d` 或单源上限 `4096`（全场景默认总显存上限 `64 MiB`）时返回 `LNV_ERR_LIMIT_EXCEEDED`；零尺寸且布局未定案时跳过本帧渲染并保持上一有效帧或透明纹理。
- **Mipmap 与三线性采样**：当前 `src/render2d/render2d.c:1095-1102` 的 `smp_linear` 硬编码 `mip_filter = LNV_GPU_FILTER_NEAREST`；本节引入独立的 `smp_trilinear`（`min/mag/mip_filter = LNV_GPU_FILTER_LINEAR`）并在渲染完子树后生成完整 mipmap 链（GPU blit/降采样管线，GLES3 走 `glGenerateMipmap` 或降采样通道；不支持 mipmap 渲染时自动回退至 1 级并记 `LNV_LOG_WARN`）。
- **刷新模式**：`LIVE` 在源子树或缩放系数标脏时自动重绘；`MANUAL` 仅在首次创建或应用调用 `lnv_ui_subtree_texture_invalidate` 时重绘，静止期零 GPU 开销。
- **隐藏源节点（`hide_source`）**：源子树照常参与布局与（可选）输入/语义策略声明（默认不因隐藏源丢失布局占位），但不向主画布输出像素，仅写入目标纹理供特效层/自定义着色器引用。
- **暴露纹理句柄与生命周期**：向自定义着色器（`LNV_FILTER_CUSTOM` / `lnv_canvas_draw_custom`）与 `lnv_canvas_draw_image` 暴露借用的 `LnvRender2DImage` / `LnvGpuTexture` 句柄；该句柄仅在本次销毁、尺寸变更或设备丢失重建前有效（应用不得跨重建缓存裸句柄）。
- **防环与重入**：禁止源子树直接或间接引用自身产出的纹理（检测到环路立即跳过采样并记 `LNV_LOG_ERROR`）；所有离屏目标归 `LnvRender2D` 池管理，设备丢失后首帧自动重建并触发一次重绘。

---

## 4. 背景滤镜与液态玻璃材质（B, C, #2, #3）

### 4.1 API 形态

```c
#define LNV_CANVAS_MAX_BACKDROP_REGIONS_PER_FRAME 8u

typedef struct LnvBackdropDesc {
    uint32_t size;                     /* = sizeof(LnvBackdropDesc) */
    const LnvLayerFilterChain *filters;
    uint32_t group_id;                 /* 0 = auto; nonzero groups non-overlapping regions */
    uint32_t flags;                    /* LNV_BACKDROP_DISABLE_CACHE etc. */
} LnvBackdropDesc;

typedef struct LnvGlassStyle {
    uint32_t size;                     /* = sizeof(LnvGlassStyle) */
    float bevel_width_dp;              /* SDF bevel zone width (default proposed in OQ-2) */
    float curvature;                   /* bevel profile exponent */
    float refraction_strength;         /* refraction displacement strength */
    bool  allow_foldover;              /* mirror-ring compression near edge */
    float dispersion;                  /* chromatic dispersion; default tiny, off on low-end */
    float preblur_sigma_px;            /* dual-Kawase pre-blur radius */
    float specular_intensity;          /* directional highlight strength */
    float rim_light_intensity;         /* Fresnel/rim light strength */
    LnvVec2 light_dir;                 /* normalized light direction */
    LnvColorF tint;                    /* base tint + opacity */
    bool  adaptive_tint;               /* adjust tint against backdrop luminance (WCAG 4.5:1) */
    LnvColor8 fallback_opaque_color;   /* used when reduced_transparency is active */
    uint32_t quality_flags;            /* AUTO / FORCE_LOW_END */
} LnvGlassStyle;

/** @thread owner thread @ownership Borrows `canvas`, `radii`, `desc`. Sticky error on canvas. */
LNV_API void lnv_canvas_push_backdrop_rect(LnvCanvas *canvas, LnvRect rect,
                                           const LnvSquircleRadii *radii,
                                           const LnvBackdropDesc *desc);
LNV_API void lnv_canvas_push_backdrop_path(LnvCanvas *canvas, const LnvPathData *path,
                                           const LnvBackdropDesc *desc);
LNV_API void lnv_canvas_pop_backdrop(LnvCanvas *canvas);

LNV_API void lnv_canvas_draw_glass(LnvCanvas *canvas, LnvRect rect,
                                   const LnvSquircleRadii *radii,
                                   const LnvGlassStyle *style);
```

### 4.2 修订 `RFC-0007` 的“不读背景”假设与 Backdrop Root

1. 修订 `docs/rfc/0007-render2d-api.md:342`：普通离屏图层仍保持“不读取背景”；仅显式调用 `push_backdrop_*` / `draw_glass` 或需要读目标像素的扩展混合模式（§5.1）时，允许切分当前渲染通道并拷贝**外接矩形 + 模糊外扩像素**。
2. **Backdrop Root（W3C Filter Effects Level 2）**：若祖先满足以下任一条件，建立新的 Backdrop Root，后代背景滤镜仅采样该根内部已绘内容，防止透明度被双重施加：根画布、`opacity < 1.0`、`filter != none`、`mask`、`clip-path != none`、`backdrop-filter != none`、`mix-blend-mode != normal`。
3. **分组与重叠规则**：同层级内互不重叠的 `group_id`（或自动判定不重叠）区域共享一次切分与一份降采样金字塔（类比 Flutter `BackdropGroup` / Core Animation `groupName`）；重叠区域按绘制顺序分开切分，保证上层玻璃可见下层玻璃。
4. **脏区缓存与动画指引**：若当前外扩矩形内的背后内容绘制哈希、尺寸与滤镜参数均未变化，则直接复用上一帧快照。**淡入淡出玻璃应当动画化图层 `opacity` 而非模糊半径**；模糊半径允许动画化，可按金字塔级数间三线性插值，但其每帧重算成本须在文档中明确标注。
5. **每帧上限**：默认单帧最多 `8` 个背景滤镜区域（超限截断至纯色回退并记 `LNV_LOG_WARN`，不崩溃不触发致命错误；详见 OQ-1 关于与提前渲染 `sort_key` 共存的具体重构方案）。
6. **设备丢失与交换链重建**：所有背景快照、模糊金字塔、`R8` 阴影掩膜缓存与反馈纹理归 `LnvRender2D` 内部池托管，监听 GPU 设备恢复标志，在设备丢失/重建后的首帧清空全部池条目并按需重新分配。

### 4.3 液态玻璃（决策 C）

- 由 `LnvSquircleRadii` 的解析 SDF 梯度与斜面函数求出法线（零法线贴图开销），对预模糊背景纹理做折射 UV 偏移（可选色散时 R/G/B 三通道微小偏移，低端档位自动退回单次采样）；
- **自适应着色**：在最小金字塔级采样区域平均亮度，按 WCAG 4.5:1 对比度动态微调着色透明度；若极限情况下（如极高对比度条纹背景）仅靠微调着色仍无法达 4.5:1，则抬升着色不透明度至安全阈值（默认 0.78）或向不透明回退底色插值，并在文档明示此回退；
- **减少透明效果**：直接绘制 `fallback_opaque_color` + 静态 1 px 边框，跳过背景拷贝与着色器采样；
- **使用指引**：推荐仅用于浮动导航层（工具栏、标签栏、弹窗、Toast、侧边栏），禁止嵌套于滚动列表行或深层玻璃栈中。

---

## 5. 混合模式、合成运算、描边、渐变与文字效果

### 5.1 完整 Porter-Duff 与扩展混合模式（#11, #39）

在既有 4 种（`normal`/`add`/`screen`/`multiply`）基础上扩展 `LnvCanvasBlend`：
- **Porter-Duff 合成**：`SRC`, `DST`, `SRC_OVER`, `DST_OVER`, `SRC_IN`, `DST_IN`, `SRC_OUT`, `DST_OUT`, `SRC_ATOP`, `DST_ATOP`, `XOR`, `PLUS`；
- **W3C / Figma 混合**：`DARKEN`, `LIGHTEN`, `COLOR_DODGE`, `COLOR_BURN`, `HARD_LIGHT`, `SOFT_LIGHT`, `OVERLAY`, `DIFFERENCE`, `EXCLUSION`, `HUE`, `SATURATION`, `COLOR`, `LUMINOSITY`；
- **Photoshop / Qt `Blend` 补充**：`SUBTRACT`, `DIVIDE`, `LINEAR_BURN`, `LINEAR_LIGHT`, `VIVID_LIGHT`, `PIN_LIGHT`, `HARD_MIX`, `DARKER_COLOR`, `LIGHTER_COLOR`。

实现路径：当后端支持 `KHR_blend_operation_advanced`（Vulkan/GLES3 扩展）或 Metal framebuffer fetch 时走单通道快路径；否则复用 §4.2 的“延迟切分 + 外接矩形拷贝”机制。

### 5.2 描边增强（#12, #58）

扩展 `LnvStrokeExt`（不破坏 `stable` `LnvStroke`）：
- 虚线数组（最多 16 段）与可动画 `dash_offset`（蚂蚁线选框）；
- 渐变/图案描边（复用 `LnvPaint`）；
- 描边对齐（内/中/外）；
- 修剪路径：`trim_start`, `trim_end`（`[0, 1]`）, `trim_offset`（线条逐渐画出动画）；
- 四边独立宽度与颜色（`LnvBorderSides`，CSS 盒模型）；
- 端点装饰（marker：箭头、圆点、菱形、自定义路径）。

### 5.3 渐变与填充补全（#13, #52）

- **网格渐变（Mesh Gradient）**：`M×N`（上限 `8×8`）双三次 Coons/Bezier 色彩网格，支持逐点颜色与位置动画；
- **菱形渐变（Diamond Gradient）**：`|x| + |y|` 范数距离场；
- **渐变抖动（Dithering）**：默认在 8-bit 目标上对大面积渐变叠加蓝噪声/有序抖动（±0.5 LSB），消除暗色主题色带；
- **图案填充（Pattern Paint）**：新增 `LNV_PAINT_PATTERN`（引用 `LnvRender2DImage`、平铺模式与 2D 变换矩阵），对应 `QBrush` 纹理填充；
- **预设**：极光渐变、噪点渐变（§5.3 + §3.2 噪点滤镜组合）。

### 5.4 渐隐边缘蒙版（#15）

提供通用渐变透明度蒙版辅助函数，并在 `ScrollView` 增加可选 `edgeFade` 属性（上下/左右渐隐宽度 dp，按滚动位置动态淡入/淡出端点）。

### 5.5 文字效果、装饰与逐字形动画（#16, #59, #60）

- **`include/lunivect/text.h` 扩展**（RFC-0021 尾扩展或新版本枚举常量）：
  - `LNV_TEXT_OVERLINE = 0x4u`；
  - `LNV_TEXT_DECORATION_WAVY = 3u`（代码诊断/拼写波浪线）、`DASHED = 4u`、`DOUBLE = 5u`；
  - 独立装饰线粗细与偏移尾字段（`decoration_thickness`, `decoration_offset`；0 表示字体度量默认）。
- **文字效果**：通过字形轮廓 + §3.2 滤镜/填充实现多层文字阴影、外发光、内外描边字、渐变/图片填充文字以及可变字体轴动画（`LnvFontVariation` 插值）。
- **逐字形排版与动画（#60）**：`LnvTextLayout` 新增只读查询接口，按索引返回每个字形、字簇（grapheme cluster）、词与行的边界矩形；提供逐字形绘制回调/参数数组（局部 `LnvMat3`、`opacity`、`blur_sigma`、`color_override` 或裁剪进度），配合 §8.4 `stagger` 支持逐字模糊淡入、打字机与**卡拉 OK 式逐字渐变扫色歌词**。

---

## 6. 2D/3D 变换、粒子与 UI 集成

### 6.1 2D 透视、3D 层空间与 `Render3D` 嵌入（#17, #61）

- `LnvCanvasLayer` 尾扩展支持 `const LnvMat4 *transform3d`（4×4 行/列主序遵循 `core/math.h` 约定）与标志 `LNV_LAYER_3D_PRESERVE`（嵌套 3D 子图层共享深度缓冲/空间并按质心或平面序排序）、`LNV_LAYER_3D_BACKFACE_HIDDEN`（背面剔除）。
- UI 命中测试对祖先链 4×4 逆矩阵投影射线执行反向映射，保证翻转/倾斜卡片上的按钮精确可点。
- **UI 嵌入 `Render3D` 视图节点**：当启用 `LNV_ENABLE_RENDER3D` 时提供 `Render3DView` 控件（与 `Viewport3D` `T6-VAL-01` 衔接），将离屏 3D 渲染目标合入 UI 树并转发指针/滚轮/拾取事件。
- 全息/镭射箔卡片预设：通过 §3.2 `LNV_FILTER_CUSTOM` 读取归一化指针坐标与可选陀螺仪倾角 uniform。

### 6.2 2D UI 粒子系统（#19, #43, #62）

独立于 `Lunivect::Render3D`（可抽出纯 CPU 数学/RNG/曲线无依赖内部头供 2D/3D 共享，不增加模块依赖边）：

- **发射器形状**：点、线段、矩形、椭圆，以及**按图片或文字 alpha 采样发射**（“粒子文字”、“图标散开”）；支持拖尾发射器、恒定速率发射与一次性爆发（burst）。
- **渲染方式**：图片精灵、序列帧动画图集、任意 UI 节点作为粒子（带数量上限）、自定义着色器。
- **作用力与生命周期**：重力、吸引/排斥点、摩擦衰减、卷曲/湍流噪声、随机游走、寿命曲线（大小/颜色/透明度）、矩形/圆形碰撞边界。
- **粒子文字散开/重组（#62）**：记录每个采样粒子的原始锚点，支持弹簧回归与指针靠近斥力场。
- **硬上限**：单发射器默认上限 `4096` 粒子（移动端可配 `1024`），分配仅发生在创建/扩容时，稳态步进零堆分配。

### 6.3 UI 属性、主题令牌、Layout 语法与吸顶（#5, #66, #67）

- **UI 节点属性**（`ui_widgets.h` 增量新增，`@stability experimental`）：`filter`、`backdropFilter`、`boxShadow`（多层列表，支持 `inset`）、`material`（`none` / `acrylic` / `mica` / `glass`）、`transform3d`；对应属性标记 `LNV_PROP_ANIMATABLE`。
- **主题令牌与默认风格**：增加材质、阴影层级（elevation 0..5）与发光颜色语义令牌；默认 Dark/Light 主题对弹出层、菜单、Toast 与侧边栏提供可选材质样式开关。
- **Layout 语言语法**：扩展 `.lnvl` / `.lnvlb` 解析、语义校验与编码器，支持上述属性声明与值字面量（保留向后兼容与 fuzz 语料）。
- **吸顶定位（#66）**：归属 `Lunivect::UI` 布局引擎（见 OQ-7），新增 `sticky` 布尔属性与 `stickyOffset` 长度属性；在 `ScrollView` / `ListView` 的渲染与命中阶段按当前滚动偏移钳制分组标题位置，不触发布局重算。
- **磁吸与自定义光标层（#67）**：提供磁吸偏移修饰器（指针距中心 `< radius` 时按阻尼曲线微移）及独立顶层平滑跟随光标渲染层（遵守“减少动画”）。

---

## 7. 平台窗口材质、透明交换链与无障碍（G, H, #6, #7）

### 7.1 透明交换链 GPU API（`include/lunivect/gpu.h`，见 OQ-3）

在 `LnvGpuSwapchainDesc` 尾部按 `RFC-0021` 追加字段（或经 OQ-3 审定其他形态）：

```c
typedef uint32_t LnvGpuAlphaMode;
#define LNV_GPU_ALPHA_OPAQUE        0u   /* default: preserves existing opaque behavior */
#define LNV_GPU_ALPHA_PREMULTIPLIED 1u   /* transparent window backing (RGB premultiplied by A) */

/* Cap bit in LnvGpuCaps::features: LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN */
/* Tail field on LnvGpuSwapchainDesc (guarded by size): LnvGpuAlphaMode alpha_mode; */
```

五后端影响概览：
- **D3D11 / D3D12（Windows）**：`alpha_mode == PREMULTIPLIED` 时改用 `CreateSwapChainForComposition` + `DXGI_ALPHA_MODE_PREMULTIPLIED` + DirectComposition 绑定到 `HWND`（窗口须设 `WS_EX_NOREDIRECTIONBITMAP`）；需测试拖动/缩放时透明边缘无闪烁。
- **Metal（macOS / iOS）**：设 `CAMetalLayer.isOpaque = NO`（清屏 alpha = 0 预乘）。
- **Vulkan**：查询 `VkSurfaceCapabilitiesKHR.supportedCompositeAlpha`；Linux Wayland 常支持 `PRE_MULTIPLIED`，**Windows 上 Vulkan 通常仅支持 `OPAQUE`，故不置位能力位，返回 `LNV_ERR_UNSUPPORTED` 并退回应用内模糊**。
- **GLES3**：EGL `EGL_ALPHA_SIZE >= 8` 且表面/合成器支持预乘透明（Wayland/Android 局部支持），否则报不支持。

### 7.2 窗口材质 API 与平台矩阵

```c
typedef uint32_t LnvWindowMaterial;
#define LNV_WINDOW_MATERIAL_NONE      0u
#define LNV_WINDOW_MATERIAL_MICA      1u
#define LNV_WINDOW_MATERIAL_MICA_ALT  2u
#define LNV_WINDOW_MATERIAL_ACRYLIC   3u
#define LNV_WINDOW_MATERIAL_VIBRANCY  4u  /* macOS/iOS visual effect view */
#define LNV_WINDOW_MATERIAL_BLUR      5u  /* Android 12+ / Linux Wayland blur */
#define LNV_WINDOW_MATERIAL_GLASS     6u  /* macOS 26+/iOS 26+ NSGlassEffectView when available */

/**
 * Request native OS window backdrop material. Falls back silently to LNV_ERR_UNSUPPORTED
 * when the OS/compositor/backend cannot provide it; app should use in-app backdrop blur instead.
 * @thread owner thread @ownership Borrows `platform` and `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD.
 */
LNV_API LnvResult lnv_platform_window_set_backdrop_material(LnvPlatform *platform,
                                                            LnvPlatformWindow *window,
                                                            LnvWindowMaterial material);
```

| 平台 | 实现机制（已核对一手文档） | 约束与回退 |
| :--- | :--- | :--- |
| Windows 11 22621+ | `DwmSetWindowAttribute(DWMWA_SYSTEMBACKDROP_TYPE /*=38*/)` + `DwmExtendFrameIntoClientArea` + DirectComposition 预乘透明交换链 | 仅 D3D11/D3D12 启用；Win10 或 Vulkan 退回应用内模糊。 |
| macOS | 底层插入 `NSVisualEffectView` + `CAMetalLayer.isOpaque = NO`；macOS 26.0+ 动态探测 `NSGlassEffectView` | 自定义标题栏（`titlebarAppearsTransparent`）联动验证。 |
| iOS | 底层插入 `UIVisualEffectView`；iOS 26.0+ 探测系统液态玻璃视图 | 配合安全区与浅/深色切换。 |
| Android 12+ (API 31) | 浮动窗 `setBackgroundBlurRadius`；弹窗背后 `FLAG_BLUR_BEHIND` + `setBlurBehindRadius` | 必须注册 `addCrossWindowBlurEnabledListener`，省电模式等关闭模糊时自动切向不透明底色。 |
| Linux Wayland | 优先 `ext-background-effect-v1`（`ext_background_effect_manager_v1` / `set_blur_region`，双缓冲随 `wl_surface.commit` 生效）；旧版 KDE 回退 `org_kde_kwin_blur` | 无协议则不透明；X11 明确返回 `LNV_ERR_UNSUPPORTED`。 |

### 7.3 `LnvSystemPrefs` 减少透明效果（H, #7）

在 `include/lunivect/platform.h` 尾部按 `RFC-0021` 追加：
- `#define LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN 0x8u`
- `bool reduced_transparency;`（`default false`）

OS 查询与变更监听：
- Windows：读取 `HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize\EnableTransparency`（`0` 表示减少透明），监听 `WM_SETTINGCHANGE`；
- macOS：`NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceTransparency` + `accessibilityDisplayOptionsDidChangeNotification`；
- iOS：`UIAccessibility.isReduceTransparencyEnabled` + `UIAccessibility.reduceTransparencyStatusDidChangeNotification`；
- Android / Linux：无等价全局开关，`KNOWN` 位保持清零。

当 `reduced_transparency == true` 时，`LnvApp` 同步通知 `LnvUi`，所有背景滤镜与玻璃材质自动退回不透明底色加静态边框。

---

## 8. 动效、过渡、快照与触觉同步（I, J, K）

### 8.1 减少动画行为修订（决策 I）

当前 `src/ui/ui_anim.c:448` 在 `lnv_anim_driver_reduced_motion(ui->anim_driver)` 为真时直接取消/跳过风格过渡（0 ms 瞬跳）。本 RFC 修订为：
- 大幅位移、缩放、视差、弹簧过冲、共享元素飞行与形状变形 → 替换为约 **150 ms 透明度淡入淡出**或直接呈现终态，禁止突兀瞬闪；
- 循环装饰动画（呼吸光、流光、shimmer）与装饰性 Lottie → 停在首帧/静态代表帧；
- 表达明确进度的指示器（进度条、加载旋钮）→ 保留动画。

### 8.2 隐式布局 FLIP、退场保留状态与共享元素（J, #8, #63）

- **隐式布局 FLIP**：按节点开关 `layoutTransition`。布局计算后比对前后矩形，通过瞬态变换与透明度插值过渡，**动画期间不每帧重跑布局**；父节点缩放时对子节点施加反向缩放补偿以保护文字与圆角清晰度。
- **退场保留状态（Exiting Lifecycle）**：
  - 节点被移除（含 `when`/`Repeat` 删除）且配置了退场过渡时，进入内部 `EXITING` 态并挂接至父层退场链表；
  - `EXITING` 期间继续参与绘制，但**不参与命中测试、焦点获取、Tab 遍历、无障碍语义树暴露及路径 `lnv_ui_find`**；
  - **句柄与销毁契约**：对外部调用方而言，自 `lnv_node_destroy` 调用起该节点的公开 `LnvNode` 句柄**立即递增代际失效**（任何后续 `lnv_node_get`/`set`/`focus` 返回 `LNV_ERR_STALE_HANDLE`，回调内亦不会再触发该节点的事件）；内部保留只读绘制快照或受控内部槽位直至退场动画完成（或父节点销毁 / `lnv_ui_destroy` 时立即回收，零悬空指针、零泄漏）。
- **共享元素与快照过渡（#63）**：飞行元素挂在顶层覆盖层绘制；整页切换支持 `lnv_ui_capture_subtree_snapshot` 将旧子树光栅化为瞬态离屏纹理，与新状态做交叉淡入淡出或矩形形变（类似 CSS View Transitions），不强制两边节点一一对应。

### 8.3 物理、打断、路径运动与编排（#20, #21, #22, #45, #64, #68）

- **可打断/可重定向（#22）**：目标值变更时，弹簧继承当前位置与速度平滑转向；缓动与关键帧定义速度匹配或残余时间重插值规则。
- **分段线性缓动（#64）**：`animation.h` 新增 `LNV_EASE_LINEAR_POINTS`（最多 64 个单调 `(t, y)` 控制点，类似 CSS `linear()`，可在 JSON/主题中表达自定义弹簧近似曲线）。
- **路径运动与物理（#45）**：沿 `LnvPathData` 贝塞尔弧长采样移动（复用 §2.3），可选切线自动朝向；角度按最短弧（`[-180°, +180°]`）插值；`SmoothedAnimation` 限速平滑追踪；摩擦衰减（惯性滚动）与重力；确认既有 `PARALLEL`/`SERIAL` 时间轴组支持显式延迟与时间点动作回调。
- **手势与滚动驱动（#20）**：定义归一化手势/滚动进度绑定接口（与 `T7-TOUCH-01` 手势识别器衔接），支持跟手拖动、惯性释放、越界回弹、吸附点（snap points）与滚动视差。
- **错开（#21）**：提供 `lnv_anim_stagger_delay(index, step_ns, easing)` 等辅助函数。
- **触觉同步（#68）**：时间轴/关键帧支持可选触觉标记（复用 `platform.h:542` `LnvHapticKind`），在按下、吸附、到达边界时于主线程回调平台触觉接口。

### 8.4 过渡预设、交互微动效与图标符号动效（#18, #24, #46）

- **Material 3 四种过渡预设（#46）**：容器变形、共享轴（X/Y/Z）、淡出淡入切换、淡入缩放；
- **主题切换动画（#46）**：亮/暗/品牌主题切换时插值语义色令牌（或配合 §8.2 快照交叉淡入淡出）；
- **列表项增删动画（#46）**：`ListView` 虚拟化插入/删除/移动偏移过渡（不影响不可见项零分配预算）；
- **交互微动效（#18，主题可选内置）**：按下缩放、点击涟漪、悬停抬升（阴影层级过渡）、光标跟随高光、聚焦光圈、微光扫过（shimmer）与骨架屏占位；
- **图标符号动效（#24）**：与 `T5-UI-08` 矢量图标配合，提供弹跳、脉冲、替换过渡与分层绘制顺序动效。

### 8.5 形状变形（K, #27）

- **1.0 内置**：圆角矩形与圆（以及平滑圆角系数）之间通过插值 `LnvSquircleRadii` 实现零顶点开销 SDF 变形。
- **开放评估（OQ-4）**：参数化圆角多边形变形（特征点映射 + 三次贝塞尔对齐，参考算法思路不抄代码）与 1.x 任意 SVG 路径变形。

---

## 9. 取色、动图、设计令牌与外部格式模块（#9, #23, #30, #38, #44, L）

### 9.1 从图片取主题色（#38）

纯 CPU 算法，复用 §2.2 Oklab：对缩小后的图像像素（上限采样 `128×128`）执行确定性 K-Means/中位切分聚类提取主色与 5 组调色板，生成高可读配色；Android 12+ 可选读取系统动态配色令牌（`Material You`），查不到时回退应用种子色。

### 9.2 动图与序列帧（#44，建议归 `Lunivect::Image`，见 OQ-7）

新增增量帧解码 API（GIF87a/89a、APNG 多帧、动画 WebP）：
- **安全硬上限**：单帧尺寸上限 `4096×4096`、总帧数上限 `1024`、解码总内存预算上限 `128 MiB`（单调校验 + `lnv_mul_overflow_size`）；
- **fuzz 目标**：`fuzz_gif`、`fuzz_apng`、`fuzz_anim_webp`（加入 CI fuzz 列表）；
- 精灵表（sprite sheet）播放辅助放 `Render2D` / `Game2D`（零解码开销，按帧索引切 UV）。

### 9.3 设计令牌导入工具（#30）

放在 `tools/design_tokens/`（离线 CLI，运行时零 JSON 解析开销）：
- 读取 **W3C Design Tokens (DTCG)** 与 **Figma Variables** 导出 JSON，输出主题 C/二进制/Layout `.lnvl` 文件；
- 支持多模式（light / dark / brand）运行时切换并配合 §8.4 主题过渡动画；
- JSON 属不可信输入：限制文件大小 `8 MiB`、嵌套深度 `32`、令牌数 `16384`，并配 `fuzz_design_tokens`。

### 9.4 `Lunivect::Ext::Lottie`（L, #9）

- **定位**：可选构建模块（`LNV_ENABLE_EXT_LOTTIE`，默认关），纯 C17 编写，**输出为 Render2D 图元/图层绘制命令**（自然进入 D3D11/D3D12/Vulkan/Metal/GLES3 全后端 Golden）。
- **1.0 支持子集**：形状层、矩形、椭圆、贝塞尔路径、纯色与线性/径向渐变填充及描边、变换关键帧与贝塞尔缓动、修剪路径（复用 §5.2）、不透明度、深度有限的预合成（precomp）。
- **1.0 明确不支持**：表达式、文字层、Merge Paths、亮度遮罩、AE 特效、3D 图层。解析时遇到不支持项必须返回 `LNV_ERR_UNSUPPORTED`（不静默丢弃），并填写出错层索引/名称诊断。
- **安全与已知漏洞教训**：针对开源实现 `rlottie` 2026 年公开的多起溢出漏洞（如 Ubuntu `CVE-2026-47318` / `CVE-2026-91826` 栈溢出、Debian `CVE-2026-19588` / `CVE-2026-49510` 整数溢出/截断、`CVE-2026-108978` 堆溢出），本模块强制：
  - 硬上限：文件 `4 MiB`、JSON 深度 `32`、预合成递归深度 `8`、重复器实例总数 `256`、单层关键帧 `4096`、总路径点数 `65536`、画布尺寸 `4096×4096`；
  - 所有数组/字节分配一律走 `lnv_mul_overflow_size` / `lnv_add_overflow_size`；
  - 配备 `fuzz_lottie` 并纳入 CI fuzz 门禁。
- **工作量重新估算**：解析器与数据模型 ~1,100 行 + 关键帧/缓动插值 ~600 行 + Render2D 桥接与修剪/预合成 ~900 行 + 单测/Golden/fuzz ~1,000 行，合计约 **3,000–4,200 行 C17**，约 **1.2–1.5 人月**。

### 9.5 `Lunivect::Ext::Svg` 边界（#23）

静态 SVG 子集导入（路径、基础形状、变换、渐变、裁剪、蒙版、透明度、描边）**建议另开独立 RFC**（复用 §2.3 路径运算），本 RFC 明确其边界：禁用脚本、禁用外部实体与外部 URI（防 XXE/SSRF）、不支持 SMIL 动画，必须配备 `fuzz_svg` 与资源上限。

---

## 10. 性能预算、移动端降级策略与 Golden 验证

### 10.1 设计性能预算（目标值，实测数据待基准工具产出）

> **说明**：下表为**设计目标预算**，并非实测结果。实施阶段须在参考桌面机与 Adreno 650 平板运行基准程序生成机器报告后回填真实数据（不得填入未经本机基准工具验证的第三方跑分）。

| 场景 | 参考桌面 1080p 目标 | Adreno 650 平板目标 | 降级开关 |
| :--- | :--- | :--- | :--- |
| 单层 σ=12 dual-Kawase 模糊 | ≤ 0.6 ms | ≤ 1.8 ms | 降采样起始倍率 0.5× → 0.25× |
| 8 个背景模糊区域（分组后，1080p 60 FPS） | ≤ 3.5 ms 总计 | ≤ 7.0 ms 总计 | 超过预算档自动降为低采样 / 关噪点 |
| 液态玻璃（单导航条） | ≤ 1.2 ms | ≤ 2.8 ms | 低端关闭色散（3→1 采样）与折返 |
| 选择性辉光（半分辨率 5 级） | ≤ 1.0 ms | ≤ 2.2 ms | 金字塔级数 5 → 3–4 |
| 稳态静态背景复用 | ≤ 0.1 ms（跳过重算） | ≤ 0.2 ms | 脏区哈希未变则零重绘 |

### 10.2 全后端 Golden 与实机验证硬要求

- 每类新增效果均须覆盖 **D3D11、D3D12、Vulkan、Metal、GLES3** 五后端及多 DPI（100% / 125% / 200%）Golden 参考图（Metal 取自 macOS CI 制品，GLES3 在 Adreno 650 平板上实测）；
- 必测专项回归：设备丢失/交换链重建后的缓存纹理清空与恢复、背景滤镜 Backdrop Root 隔离、重叠双玻璃、Windows 透明窗口拖动缩放无闪烁、Android 12+ 跨窗口模糊动态开关、减少透明/减少动画开关切换。
- 必配 fuzz 目标：`fuzz_cube_lut`、`fuzz_lottie`、`fuzz_design_tokens`、`fuzz_gif`、`fuzz_apng`、`fuzz_anim_webp`、`fuzz_svg`（对应模块 PR 中接入 CI）。

---

## 11. 开放问题（交 Claude 审定）

### OQ-1 · 背景滤镜与现有 `sort_key` 提前渲染共存方案（见 B）

- **现状**：`src/render2d/render2d.c:1495-1560` 将所有离屏图层/遮罩按 `sort_key` 降序提前渲染至各自池纹理，主 pass `0` 最后执行。
- **方案 A（推荐）**：保留既有提前渲染快路径（无 backdrop/高级混合帧零开销）；引入**依赖分段（pass barrier）**——仅当某图层或其子树包含 `backdrop` / 需读目标混合模式时，将其祖先路径切分为有序阶段（`phase 0` 绘背景 → 切分拷贝+模糊 → `phase 1` 绘玻璃与前景），各阶段内仍按 `sort_key` 提前渲染不相互依赖的子图层。
  - 优点：零回归影响普通 2D/UI 帧，可最大化批量与分组快照复用。
  - 代价：pass 调度器需增加约 250–400 行拓扑分段与跨阶段资源引用计数。
- **方案 B**：在存在 backdrop 的帧里整体退回按录制顺序流式切分 render pass。
  - 优点：实现简单（~120 行）。
  - 代价：破坏同层多个互不重叠玻璃的批处理与合并，移动端 TBDR 通道切换开销倍增。
- **建议**：方案 A。

### OQ-2 · 液态玻璃默认参数与多玻璃融合是否进 1.0（见 C）

- **参数初始默认值建议**：`bevel_width_dp = 14.0f`、`curvature = 2.5f`、`refraction_strength = 0.25f`、`allow_foldover = false`、`dispersion = 0.015f`（低端 0）、`preblur_sigma_px = 12.0f`、`specular_intensity = 0.45f`、`rim_light_intensity = 0.35f`、`tint = {1,1,1,0.18}`、`adaptive_tint = true`。
- **多玻璃融合（smooth-min，类似 `GlassEffectContainer`）**：
  - **方案 A（推荐）**：1.0 **支持**同容器共享快照 + 最多 8 个圆形/圆角矩形液态玻璃的 SDF `smooth-min` 融合（复用 §3.5 粘液融合数学核，增量工作量约 400–600 行着色器/CPU 打包，性能可控）。
  - **方案 B**：1.0 仅做单块玻璃与共享快照，多玻璃融合推迟 1.1。
- **建议**：参数默认值按上述初值进实现并通过 Golden/人工验收微调；多玻璃融合选方案 A。

### OQ-3 · 透明交换链 GPU API 形态（见 G）

- **方案 A（推荐）**：按 §7.1 在 `LnvGpuSwapchainDesc` 尾部追加 `LnvGpuAlphaMode alpha_mode`（`RFC-0021` 规则），并新增 `LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN` 能力位；D3D11/D3D12 用 `CreateSwapChainForComposition` + DirectComposition，Metal 用 `isOpaque = NO`。
  - 优点：最小接口增量，零破坏旧调用方。
  - 代价：D3D11/D3D12 需新增 ~350–500 行 DirectComposition 生命周期与 resize 同步代码。
- **方案 B**：新增独立函数 `lnv_gpu_swapchain_create_transparent(...)`。
  - 优点：隔离既有 swapchain 创建路径。
  - 代价：函数面重复，未来扩展色彩空间/HDR 需两套维护。
- **建议**：方案 A。

### OQ-4 · 参数化圆角多边形变形放 1.0 还是 1.1（见 K）

- **工作量估算**：特征点检测/规范化 + 圆角多边形立方贝塞尔生成 + 拓扑对齐与插值约 **1,200–1,800 行 C17**（含单元与 Golden 测试，算法思想参考公开几何方法、独立实现不抄代码）。
- **方案 A**：放 1.0，作为 `T6-FX-09` 子项。
- **方案 B（推荐）**：1.0 先交付零开销的圆角矩形↔圆与平滑系数 SDF 变形（决策 K 已定），参数化多边形变形放 **1.1**，避免挤占 1.0 核心视觉效果、Lottie 与 Android 实机收尾窗口。
- **建议**：方案 B。

### OQ-5 · 原 1.x 候选条目（#25–#27, #69, #70）评估

（注：#28 图片特效预设、#29 动态取色、#30 设计令牌导入已提前至 1.0，见 §3.6、§9.1、§9.3。）

| 条目 | 工作量估算 | 建议阶段 | 理由 |
| :--- | :--- | :--- | :--- |
| #25 广色域 P3 与 HDR UI 颜色 | ~2–3 人月（全管线色彩管理、Theme/Canvas/文字/五后端 HDR） | 1.1（本 RFC §3.4 保留浮点强度接口不堵路） | 涉及全 UI 色彩空间与屏幕校色测试，范围大；1.0 仅保留 HDR 发光强度接口。 |
| #26 Rive 动画（含状态机） | ~3–5 人月（二进制格式、骨骼/IK、状态机） | 1.x（单独 RFC + ADR） | 与 Lottie 并行维护成本高，1.0 已交付 Lottie。 |
| #27 任意 SVG 路径自动变形 | ~1–1.5 人月 | 1.x | 拓扑歧义多、调优重，普通 UI 可由圆角变形/Lottie 覆盖。 |
| #69 镜头散景与景深模糊 | ~0.5–1 人月 | 1.x（或可选内置滤镜） | 主要服务摄影/视频编辑器，普通界面需求低。 |
| #70 通用动画状态机 | ~1.5–2 人月 | 1.x（与 #26 协同） | 需先稳定 1.0 过渡预设与时间轴编排。 |

### OQ-6 · 渲染线程动画（#47）与可视化效果编辑器（#48）

- **#47 渲染线程动画**：
  - 前提：`docs/architecture/08-threading.md` 的 `LNV_APP_RENDER_THREAD` 尚未启用；需先完成命令队列双缓冲、线程安全属性快照（仅白名单：`transform`、`opacity`、滤镜标量参数）、输入与窗口 resize 同步、设备丢失重同步，估算 **2.0–3.0 人月**。
  - **方案 A**：1.0 强行启用渲染线程并迁移变换/透明动画（高回归风险，波及五后端交换链与 IME/平台线程约束）。
  - **方案 B（推荐）**：1.0 先将动画评估数据结构设计为不可变双缓冲快照（不堵路），实际独立渲染线程切换放 **1.1**（或 Phase 7 桌面/移动端帧率实测确实出现 UI 阻塞掉帧后再单开 RFC 启用）。
- **#48 可视化效果编辑器**：
  - 属于 Studio 工具，建议 **1.x**；本 RFC §3.2 `LnvFilterOp` 与 `LnvLayerStyle` 已采用平坦可序列化的参数阵列，天然适合日后由节点图编辑器生成。

### OQ-7 · 模块归属确认（#44, #57, #66）

- **#44 动图解码（GIF/APNG/动画 WebP）**：归 `Lunivect::Image`（方案 A，推荐）还是独立 `Lunivect::Ext::AnimImage`（方案 B）？建议 A，与现有 PNG/JPEG 复用同一安全限额模型。
- **#57 路径运算**：归 `Lunivect::Core`（新 `core/path_ops.h`，方案 A，推荐）还是新模块？建议 A，Core 本身已含 `core/path.h`，零新增依赖边。
- **#66 吸顶定位**：归 `Lunivect::UI` 布局引擎（方案 A，推荐），因 `ScrollView`/`ListView` 与 #20 滚动联动均在 UI 层。

### OQ-8 · 实现 PR 拆分与依赖路线（`T6-FX-01`–`T6-FX-12`）

已同步登记到 `TASKS.md`（状态 `not started`，待本 RFC `Accepted` 后启动）：
- `T6-FX-01`：Core 平滑圆角、Oklab/OKLCH 色彩 API 与渐变色空间（#10, #51）
- `T6-FX-02`：Core 路径运算 `path_ops.h`（#57）
- `T6-FX-03`：Render2D 图层滤镜链、阴影/发光缓存、颜色矩阵/色调、Photoshop 样式、蒙版与 3D LUT + `fuzz_cube_lut`（#1, #14, #34–#37, #40, #49, #50, #53, #55, #56）
- `T6-FX-04`：Render2D 辉光 Bloom、帧反馈、网格扭曲、UI 子树离屏纹理源（§3.7，Opus 工作包 E，含 mipmap 与三线性采样器）、自定义滤镜模式与内置效果/光效预设 + GLES3 接线（#4, #31–#33, #41, #42, #54, #65）
- `T6-FX-05`：Render2D 背景滤镜、Backdrop Root、液态玻璃与全后端设备丢失恢复（#2, #3, OQ-1/OQ-2）
- `T6-FX-06`：完整混合模式/Porter-Duff、描边增强、网格/菱形/图案填充与渐隐边缘蒙版（#11–#13, #15, #39, #52, #58）
- `T6-FX-07`：文字装饰扩展、文字效果与逐字形动画（#16, #59, #60）
- `T6-FX-08`：2D 透视/3D 图层、`Render3D` 嵌入视图、2D 粒子与粒子文字（#17, #19, #43, #61, #62）
- `T6-FX-09`：GPU 透明交换链、`Platform` 窗口材质与 `LnvSystemPrefs.reduced_transparency`（#6, #7, OQ-3）
- `T6-FX-10`：UI 效果属性、Layout 语法、默认材质主题、吸顶与动效/过渡/减少动画修订（#5, #8, #18, #20–#22, #24, #45, #46, #63, #64, #66–#68）
- `T6-FX-11`：图片动态取色、设计令牌导入 CLI 与动图增量解码（#30, #38, #44）
- `T6-FX-12`：`Lunivect::Ext::Lottie` 纯 C17 子集模块、`fuzz_lottie` 与全后端 Golden（#9, #23 另开 RFC）

---

## 12. 一手参考出处（已核验）

- Wayland `ext-background-effect-v1` 协议：`https://wayland.app/protocols/ext-background-effect-v1`（`ext_background_effect_manager_v1` / `ext_background_effect_surface_v1`，双缓冲 `set_blur_region`）
- Windows 11 `DWMWA_SYSTEMBACKDROP_TYPE`（= 38）与 `DWMSBT_MAINWINDOW`：`https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwmwindowattribute`
- Android 12+（API 31）窗口模糊与监听器：`https://developer.android.com/reference/android/view/WindowManager#addCrossWindowBlurEnabledListener`、`setBackgroundBlurRadius` / `FLAG_BLUR_BEHIND`
- Apple 减少透明度与玻璃视图：`NSWorkspace.accessibilityDisplayShouldReduceTransparency`、`UIAccessibility.isReduceTransparencyEnabled`、`NSVisualEffectView`、`CAMetalLayer.isOpaque`、`NSGlassEffectView`（macOS 26.0+）
- W3C Filter Effects Level 2（Backdrop Root 定义）：`https://drafts.fxtf.org/filter-effects-2/`
- `rlottie` 2026 公开溢出漏洞记录：`CVE-2026-47318`（Ubuntu USN-8559-1/2）、`CVE-2026-91826`、`CVE-2026-19588` / `CVE-2026-49510`（Debian 安全跟踪）、`CVE-2026-108978`
- Jimenez（SIGGRAPH 2014）*Next Generation Post Processing in Call of Duty: Advanced Warfare*（13-tap 降采样 / 3×3 tent 升采样辉光）
- 设计令牌格式：W3C Design Tokens Format（DTCG）
