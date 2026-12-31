# RFC-0029 · 视觉效果、材质与动效补齐

- **状态**：Accepted（范围与架构，2026-12-21，Claude，PR #378；Rev 2 / `T6-FX-01` 已于 PR #382 定案并由 PR #386 合入；`T6-FX-02` 由 PR #392 定案；**`T6-FX-03` 第 1、2 部分的精确 API 见 §3.2.1、§3.2.2，`T6-FX-05` 第 1 部分见 §4.1、§4.2，2026-12-22 由 Claude 审定；`T6-FX-04a` 见 §3.4，2026-12-24**；`T6-FX-06` 见 §5.0–5.4，2026-12-27 审定）
- **任务**：`T6-RFC-03`（Rev 2 / `T6-FX-01` 已合入；`T6-FX-02` 精确 API 文档 PR）
- **起草**：Neon（2026-12-21）
- **审定**：Claude（2026-12-21，开放问题 `OQ-1`–`OQ-8` 定案见 §11，Rev 2 / `T6-FX-01` 已定案；`T6-FX-02` 精确 API 待审）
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

- **A. 模糊算法（Rev 2 修订）**：半径固定且 `sigma_x == sigma_y` 时用 dual-Kawase（或 σ ≤ 6 px 两遍分离高斯）；**半径处于动画中，或 `sigma_x != sigma_y` 时，改用“降采样到工作 σ ≤ 4–6 px 再做分离高斯”**，避免 dual-Kawase 金字塔级间插值时 HDR 高光跳变。Smol Gaussian（4σ 截断 + B 样条放大）放 1.x。中间纹理用 `RGBA8_UNORM`（阴影/发光掩膜用 `R8_UNORM`）；各后端丢弃附件内容写法：**D3D12 `BEGINNING_ACCESS_TYPE_DISCARD`、D3D11 `ID3D11DeviceContext1::DiscardView`、Vulkan `DONT_CARE`、Metal MSAA 用 `memoryless` + `MultisampleResolve`、GLES3 `glInvalidateFramebuffer`**。
- **B. 背景滤镜**（**2026-12-22 修订：改为“重放”，不切分通道、不拷贝，也不设每帧数量阈值，见 §4.2；下面是当时的方案，仅供对照**）：延迟切分渲染通道（遇到背景区域才结束当前通道，有 MSAA 先 resolve），只拷贝外接矩形并按滤镜依赖半径外扩防黑边/竖条；**组合滤镜自上而下传递输出范围（coverage），避免小面板对整屏模糊**；同层互不重叠区域分组共享快照；普通毛玻璃（`push_backdrop_*`）重叠时按绘制顺序分开处理（上层可见下层）；**液态玻璃（`draw_glass`）见决策 C（永远不采样别的玻璃）**；遵循 W3C Filter Effects Level 2 **Backdrop Root** 语义；调试构建统计每帧背景拷贝次数，超过每帧 8 个阈值时告警；背后内容与区域未变时复用上一帧缓存。
- **C. 液态玻璃留 1.0（Rev 2 修订；精确接口与算法以 §4.3 为准，2026-12-22）**：**液态玻璃（`draw_glass`）永远不采样别的玻璃**——背景快照取在玻璃组绘制之前，同容器内多块玻璃靠 SDF smooth-min 融合；短边 `< 110 dp` 的小控件斜面宽度和折射高度按短边比例的平方缩小；提供 **Clear / Tinted** 两种变体（Clear 用于照片/视频上并加底暗化；小控件按背后亮度翻转亮暗外观）；高光随倾斜/触点移动 `<= 6 px`（减少动画时取消移动）；增加 `splay`（边缘高光展开）参数；OQ-2 默认值在 `T6-FX-05` 精确 API 文档 PR 统一参数化后重定（参考：IOR ≈ 1.52，色散默认 ≈ 0.10、超过 0.25 显廉价）。
- **D. 阴影与发光（Rev 2 补充）**：平滑圆角矩形走 Raph Levien（2020）超椭圆距离场**解析阴影快路径**（无分支、无离屏，补内阴影、扩展与多层）；任意形状用 `R8` 单通道掩膜降采样模糊，按 `(形状哈希, 缩放, σ)` 缓存；内阴影/内发光复用反转掩膜，且**纹理边界外按 `1.0` 填充**，避免假亮边。
- **E. 颜色矩阵与工作色彩空间（Rev 2 补充）**：采用 W3C `feColorMatrix` 亮度权重（`0.213 / 0.715 / 0.072`）及 CSS 亮度/对比度/饱和度/色相旋转定义；运算前解预乘、运算后重新预乘并截断。**滤镜链工作色彩空间**：默认按 CSS 滤镜函数规定（核对中，默认 sRGB），可选 `linearRGB`（SVG 默认 `color-interpolation-filters: linearRGB`，SVG 导入路径使用后者）；默认滤镜外扩参照 SVG `-10% / 120%`。单图元内联着色器计算，子树级才走离屏图层。
- **F. 辉光（Bloom）留 1.0（Rev 2 补充；2026-12-24 修订：做成一种图层滤镜，没有逐图元的发光标记，中间格式只用 `RGBA16F` 和 `RGBA8`，精确接口与算法见 §3.4；下面是当时的方案）**：默认**选择性辉光**（仅声明发光的节点/图元绘制进半分辨率发光缓冲，避免误伤普通白字），允许强度 `> 1.0`；**缓冲格式优先级：`R11G11B10F`（32 位，优先）→ `RGBA16F` → `RGBA8` + 强度编码**（GLES3 上 `R11G11B10F`/`RGBA16F` 需 `EXT_color_buffer_float`）。算法为 Jimenez SIGGRAPH 2014 多级金字塔。“减少透明效果”不影响辉光，“减少动画”仅影响辉光动画。
- **G. 窗口材质平台约束（Rev 2 修正 macOS 视图层级）**：Windows 需 Win11 22621+、`WS_EX_NOREDIRECTIONBITMAP` + DirectComposition + `DXGI_ALPHA_MODE_PREMULTIPLIED` 交换链 + `DwmExtendFrameIntoClientArea`（Vulkan Windows 报告不支持；**GL/GLES3 透明窗与 Vulkan 外部内存 DComp 共享表面均放 1.x**）；**macOS Metal 视图必须放在 `NSVisualEffectView` 的 `contentView` 内，禁止作为同级兄弟（否则材质失效，见 winit#4205）**，macOS 26.0+ 探测 `NSGlassEffectView`；iOS 用 `UIVisualEffectView` + `CAMetalLayer.isOpaque = NO`（EDR 需 `wantsExtendedDynamicRangeContent = YES`）；Android 12+ 监听 `addCrossWindowBlurEnabledListener`；**Linux Wayland 模糊半径由合成器决定、客户端不可指定（API 半径参数在 Wayland 无效；KWin/Mutter 裁剪语义不同）**，X11 不支持。
- **H. 减少透明效果查询（Rev 2 补充）**：Windows 读 `HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize\EnableTransparency` 并监听 `WM_SETTINGCHANGE`；macOS 用 `accessibilityDisplayShouldReduceTransparency`（注意核对 macOS 26.1+ 优先于 Liquid Glass 开关与 iOS 27 全局透明度滑块语义）；iOS 用 `UIAccessibility.isReduceTransparencyEnabled`；Android 与 Linux 无对应开关，known 位不置。
- **I. 减少动画与 WCAG 2.2.2（Rev 2 补充）**：调度器分 **`FULL` / `REDUCED` / `INSTANT`** 三态；被关掉的动画一步跳到终值并**照常派发完成回调**，**禁止把 `dt` 乘 0**（否则弹簧失稳、退场节点永不回收）。大幅位移/缩放/视差/共享元素在 `REDUCED` 下改为 ~150 ms 淡入淡出（修订 `src/ui/ui_anim.c:448`）。**Android `ANIMATOR_DURATION_SCALE`**：非 0 时乘到所有动画时长上，仅 0 映射为 `REDUCED`。**WCAG 2.2 SC 2.2.2**：自动播放超过 5 秒的装饰性动画（Lottie、跑马灯、粒子、循环光效）无论是否开启减少动画都必须可暂停/停止（提供全局开关与单动画暂停接口）。
- **J. 动效实现要点（Rev 2 修订）**：纯位移继续用 FLIP（只改变换）；**尺寸变化默认每帧局部重排该子树**（节点可选：变换 / 局部重排[默认] / 交叉淡化；设子树节点数代价上限，超过自动退化为交叉淡化）。退场动画期间节点处于“退场保留”态；共享元素用顶层飞行覆盖层并支持**跨父节点移动子树保留状态**（类似 `movableContentOf`）。
- **K. 形状变形**：1.0 内置圆角矩形与圆之间的 SDF 圆角半径插值与参数化圆角多边形变形（OQ-4）；**同拓扑路径逐点插值**（`path_ops` 公共 API，Lottie 路径关键帧复用）；任意 SVG 路径自动变形放 1.x。
- **L. Lottie 留 1.0（Rev 2 扩子集 + 离线编译路径）**（2026-12-25 负责人改为 1.0 之后，见 `docs/decisions/2026-12-25-optional-modules-after-1.0.md`；下面的设计不变）：自研纯 C17 子集模块 `Lunivect::Ext::Lottie`（按 airbnb 官方逐端基线扩子集，工作量改估 **6–9 人周**）；**增加构建期离线编译工具**将 Lottie JSON 编译为紧凑二进制，运行时可只链接二进制播放器而不带 JSON 解析器（SVG 导入同理写明两条路径），保留运行时 JSON 播放器为可选模块；严格溢出检查、环检测、`fuzz_lottie`。

### 1.2 按需与零代价（对齐 2026-12-21 负责人决定）

1. **构建期按需裁剪（关闭的模块不进二进制）**：

   | 子模块 | 构建开关（暂定，首 PR 定稿） | 默认值 | 体积估算（实现后以 `map_size_breakdown.py` / `nm_size_breakdown.py` 实测回填） |
   | :--- | :--- | :---: | :--- |
   | 背景滤镜与液态玻璃 | `LNV_R2D_BACKDROP` | ON | 待实测回填（目标轻量着色器 + 池按需分配） |
   | 辉光 Bloom | 随图层滤镜（`LNV_RENDER2D_FILTERS`），不单设开关 | ON | MSVC Release 约 23 KB（不含 GLES3） |
   | 内置效果库与光效预设（含低优散景/景深） | `LNV_R2D_EFFECT_PRESETS` | OFF（可选） | 待实测回填 |
   | 2D UI 粒子系统 | `LNV_R2D_PARTICLES` | OFF（可选） | 待实测回填 |
   | 平台窗口材质 | `LNV_PLAT_WINDOW_MATERIAL` | ON（随平台） | 待实测回填 |
   | 动图解码（GIF/APNG/动画 WebP） | `LNV_IMAGE_ANIMATED` | OFF（可选） | 待实测回填 |
   | `Lunivect::Ext::Lottie` | `LNV_ENABLE_EXT_LOTTIE` | OFF（可选） | 待实测回填 |
   | 设计令牌导入 CLI | 离线 `tools/design_tokens/` | 不进运行时 | 0 B（运行时零开销） |

2. **运行时零代价**：
   - 应用未用到某效果时，**不多一次渲染通道、不编译其着色器、不分配任何中间纹理**；
   - 着色器与管线在**第一次实际使用**时按需创建并写入管线缓存；
   - 无背景滤镜且无读目标混合模式的帧，GPU 命令流与改动前完全一致；须由 Golden 与基准证明“不用任何效果的帧，GPU 命令数和每帧分配次数与改动前一致”。

### 1.3 精确 C API 分模块定稿流程

本 RFC 已以“范围与架构”身份 Accepted。**每个 `T6-FX-*` 任务的第一个 PR 必须是纯文档 PR**：将该子模块的精确 C 声明（完整结构体布局、每个新带 `size` 结构体的 `*_default()` 初始化函数、`@thread` / `@ownership` / `@return`、错误码、硬上限与可选指针 `NULL` 语义）作为本 RFC 的修订提交，**待 Claude 批准后再编写实现代码**。当前已给出 C 声明的部分（§2.2、§3.4、§3.7 结构体、§4.1、§7.2、§7.3）可随第一批任务直接定稿。

---

## 2. Core 基础与 `T6-FX-01` 精确公共 API（平滑圆角、`corner-shape`、感知色彩空间与路径运算）

> **`T6-FX-01` 精确 C API 定稿区（本 PR 待 Claude 批准后方可编写实现代码）**：所有新增符号标注 `@stability experimental`；无新依赖；**严守模块依赖方向**（`Lunivect::Core` 不包含 `render2d.h`，故 `LnvCornerShape` 独立声明 4 角半径，在 `render2d.h` 侧通过内联转换与 `LnvCornerRadii` 互通；Render2D/UI 只保留 `LnvCornerShape` 一种圆角形状类型）。

### 2.1 平滑圆角 / CSS `corner-shape` 与连续曲率（#10，Rev 2 扩展）

在 `include/lunivect/core/color_ops.h` 之外另增小型纯值头文件（或统一放 **`include/lunivect/core/shape_params.h`**，供 `Core`/`Render2D`/`UI` 共用，无堆分配、不反向依赖 `render2d.h`）：

```c
/* include/lunivect/core/shape_params.h (@stability experimental) */
typedef uint32_t LnvCornerShapeKind;
#define LNV_CORNER_SHAPE_ROUND        0u /* circular arc (superellipse n = 2, CSS K = 1) */
#define LNV_CORNER_SHAPE_SQUIRCLE     1u /* continuous-curvature corner using `smoothing` [0, 1] only */
#define LNV_CORNER_SHAPE_SUPERELLIPSE 2u /* CSS corner-shape: superellipse(K), using `exponent` = n = 2^K only */
#define LNV_CORNER_SHAPE_BEVEL        3u /* straight chamfer (n = 1, CSS K = 0) */
#define LNV_CORNER_SHAPE_SCOOP        4u /* concave quarter-circle (n = 0.5, CSS K = -1) */
#define LNV_CORNER_SHAPE_NOTCH        5u /* inward right-angle notch (CSS K = -inf) */

/**
 * Per-corner radii and corner-shape parameterization (RFC-0029 Rev 2 §2.1).
 * Independent of LnvCornerRadii so Core never depends on Render2D.
 *
 * Parameter separation:
 * - `SQUIRCLE` uses `smoothing` [0, 1] exclusively (`exponent` is ignored).
 * - `SUPERELLIPSE` uses `exponent` = actual superellipse exponent n (> 0) exclusively
 *   (`smoothing` is ignored). Relationship to CSS `superellipse(K)`: n = 2^K:
 *     round    : K =  1    -> n = 2.0
 *     squircle : K =  2    -> n = 4.0
 *     bevel    : K =  0    -> n = 1.0
 *     scoop    : K = -1    -> n = 0.5
 *     notch    : K = -inf  -> use LNV_CORNER_SHAPE_NOTCH
 *     square   : K = +inf  -> sharp corner (radius 0)
 * - In 1.0 all four corners share one `kind` (and `smoothing`/`exponent`). CSS permits
 *   per-corner shapes; per-corner overrides can be appended at the tail gated by `size`
 *   in a future revision without breaking ABI.
 * @stability experimental
 */
typedef struct LnvCornerShape {
    uint32_t size;             /* = sizeof(LnvCornerShape) */
    float top_left;            /* DIP, >= 0, non-finite clamped to 0 */
    float top_right;
    float bottom_right;
    float bottom_left;
    LnvCornerShapeKind kind;
    float smoothing;           /* [0.0f, 1.0f] for SQUIRCLE only; 0 = circular, ~0.6 = iOS/Figma */
    float exponent;            /* superellipse n (> 0, n = 2^K) for SUPERELLIPSE only */
} LnvCornerShape;

/**
 * Default-initialized LnvCornerShape (size set, circular corners of radius `r`).
 * @thread any-thread
 * @ownership Pure value.
 * @return Default LnvCornerShape value.
 * @stability experimental
 */
LNV_INLINE LnvCornerShape lnv_corner_shape_default(float r);

/**
 * Construct an LnvCornerShape from uniform radius `r` and CSS `superellipse(k)` parameter `k`
 * (`exponent = 2^k`). Special cases:
 * - `k == -inf` -> `LNV_CORNER_SHAPE_NOTCH` (preserves clamped `r`).
 * - `k == +inf` -> sharp 90-degree corner (`LNV_CORNER_SHAPE_ROUND`, radii = 0).
 * - `NaN`       -> `LNV_CORNER_SHAPE_ROUND` (`exponent = 2.0f`, clamped `r`).
 * - Finite `k`  -> `LNV_CORNER_SHAPE_SUPERELLIPSE` with `exponent` clamped to [0.0625f, 64.0f].
 * @thread any-thread
 * @ownership Pure value.
 * @return Constructed LnvCornerShape value.
 * @stability experimental
 */
LNV_INLINE LnvCornerShape lnv_corner_shape_from_css_superellipse(float r, float k);

/**
 * Map Figma-style smoothing `s` in [0, 1] to an approximate superellipse exponent n >= 2
 * for analytical SDF/shadow approximations ONLY (NOT for clipping/fill/stroke geometry).
 * Matches the 45-degree midpoint when paired with effective corner reach L_eff = (1 + s) * R:
 *   n(s) = -1 / log2(1 - (1 - 1/sqrt(2)) / (1 + s))
 *   (s = 0 -> n = 2.0, s = 0.6 -> n ~= 3.428, s = 1.0 -> n ~= 4.377).
 * Measured symmetric Hausdorff deviation vs exact Figma cubic Bezier corner:
 *   - with L_eff = (1 + s) * R: <= 1.65% of R at s = 0.6, <= 1.81% of R over s in [0, 1] (dense sampling, PR #386).
 *   - WARNING: using n with unscaled L = R deviates up to 23.1% of R at s = 1.0.
 * Non-finite inputs clamp to s = 0 (n = 2.0f).
 * @thread any-thread
 * @ownership Pure value.
 * @return Finite exponent >= 2.0f.
 * @stability experimental
 */
LNV_API float lnv_corner_smoothing_to_exponent(float smoothing);
```

**几何精确路径与近似路径分工**：裁剪、填色与描边使用连续曲率圆角的**精确构造**（iOS/Figma 风格由两段三次贝塞尔与中间圆弧组成，切点沿直边外延至 `p = (1 + s) * R`）；`lnv_corner_smoothing_to_exponent` **仅用于** Raph Levien（2020）超椭圆解析阴影与液态玻璃等 SDF 近似（配合 `L_eff = (1 + s) * R` 时最大对称 Hausdorff 偏差在 `s = 0.6` 为 `<= 1.65% R`、在 `[0, 1]` 全域为 `<= 1.81% R`，按 PR `#386` 加密抽样实测修正；原粗抽样估算为 `3.1% / 9.0%`）。裁剪、填色、描边、阴影、背景滤镜与液态玻璃一律共用 `const LnvCornerShape *`（**`NULL` 表示直角，半径 0**），不再单独定义 `LnvSquircleRadii`。

### 2.2 `T6-FX-01` 感知色彩空间与渐变色空间 API（#51，`include/lunivect/core/color_ops.h`）

新增 `include/lunivect/core/color_ops.h`（`@stability experimental`），仅依赖 `lunivect/core/math.h`；精确转换矩阵采用 Björn Ottosson 修订版（`M1`：`0.4122214708, 0.5363325363, 0.0514459929` / `0.2119034982, 0.6806995451, 0.1073969566` / `0.0883024619, 0.2817188376, 0.6299787005`；`M2`：`0.2104542553, 0.7936177850, -0.0040720468` / `1.9779984951, -2.4285922050, 0.4505937099` / `0.0259040371, 0.7827717662, -0.8086757660`；逆线性化走 `core/math.h` `lnv_srgb_to_linear` / `lnv_linear_to_srgb`）：

```c
/* include/lunivect/core/color_ops.h (@stability experimental) */
typedef struct LnvOklab {
    float L;      /* perceived lightness [0, 1] for sRGB gamut */
    float a;      /* green (-) to magenta (+) */
    float b;      /* blue (-) to yellow (+) */
    float alpha;  /* linear alpha [0, 1] */
} LnvOklab;

typedef struct LnvOklch {
    float L;      /* perceived lightness [0, 1] for sRGB gamut */
    float C;      /* chroma >= 0 */
    float h_deg;  /* hue angle in [0, 360) */
    float alpha;  /* linear alpha [0, 1] */
} LnvOklch;

/** Gradient interpolation color space (used on LnvPaint / Render2D gradient extensions). */
typedef uint32_t LnvGradientSpace;
#define LNV_GRADIENT_SPACE_SRGB   0u /* default: preserves existing Render2D behavior */
#define LNV_GRADIENT_SPACE_LINEAR 1u /* linear-light sRGB */
#define LNV_GRADIENT_SPACE_OKLAB  2u /* perceptually uniform Cartesian */
#define LNV_GRADIENT_SPACE_OKLCH  3u /* perceptually uniform polar (shorter-hue arc) */

/** Material 3-style 13-tone palette: 0,10,20,30,40,50,60,70,80,90,95,99,100. */
typedef struct LnvTonalPalette {
    uint32_t size;       /* = sizeof(LnvTonalPalette) */
    LnvColor8 tones[13];
} LnvTonalPalette;

/** Return default-initialized LnvTonalPalette (`size` set, tones zeroed). @thread any-thread @ownership Pure value. @return Default struct. */
LNV_INLINE LnvTonalPalette lnv_tonal_palette_default(void);

/** Convert sRGB8 (alpha linear) to Oklab. @thread any-thread @ownership Pure value. @return Oklab value (finite). */
LNV_API LnvOklab  lnv_color_to_oklab(LnvColor8 c);
/** Convert linear RGBA float (may exceed [0,1] for HDR) to Oklab; non-finite channels treated as 0. @thread any-thread @ownership Pure value. @return Oklab value. */
LNV_API LnvOklab  lnv_linear_to_oklab(LnvColor c);
/** Convert Oklab to clamped sRGB8 (gamut-clipped). @thread any-thread @ownership Pure value. @return Clamped LnvColor8. */
LNV_API LnvColor8 lnv_oklab_to_color(LnvOklab lab);
/** Convert Oklab to linear RGBA float (unclamped RGB for HDR/gamut checks; alpha clamped [0,1]). @thread any-thread @ownership Pure value. @return Linear RGBA. */
LNV_API LnvColor  lnv_oklab_to_linear(LnvOklab lab);

/** Convert sRGB8 to OKLCH (achromatic hues canonicalized to 0.0f). @thread any-thread @ownership Pure value. @return OKLCH value. */
LNV_API LnvOklch  lnv_color_to_oklch(LnvColor8 c);
/** Convert OKLCH to clamped sRGB8. @thread any-thread @ownership Pure value. @return Clamped LnvColor8. */
LNV_API LnvColor8 lnv_oklch_to_color(LnvOklch lch);

/** Perceptual mix in Oklab (premultiplied by alpha); t clamped to [0, 1], NaN -> 0. @thread any-thread @ownership Pure value. @return Mixed sRGB8. */
LNV_API LnvColor8 lnv_color_mix_oklab(LnvColor8 a, LnvColor8 b, float t);
/** Perceptual mix in OKLCH; t clamped to [0, 1], NaN -> 0; shorter_hue picks <= 180 deg arc. @thread any-thread @ownership Pure value. @return Mixed sRGB8. */
LNV_API LnvColor8 lnv_color_mix_oklch(LnvColor8 a, LnvColor8 b, float t, bool shorter_hue);

/** Adjust OKLCH lightness by delta_l (NaN -> 0); returns clamped sRGB8. @thread any-thread @ownership Pure value. @return Adjusted sRGB8. */
LNV_API LnvColor8 lnv_color_adjust_lightness(LnvColor8 c, float delta_l);

/** WCAG 2.x relative luminance contrast ratio in [1.0f, 21.0f] (ignores alpha; treats inputs as opaque sRGB). @thread any-thread @ownership Pure value. @return Ratio in [1, 21]. */
LNV_API float lnv_color_contrast_ratio(LnvColor8 fg, LnvColor8 bg);

/**
 * Generate a 13-tone HCT-style tonal palette from `seed` (independent C17 implementation from
 * published CAM16 / L* equations; MUST NOT copy Material Color Utilities code without an ADR).
 * @thread any-thread
 * @ownership Writes caller-owned `*out_palette` (guarded by `out_palette->size >= sizeof(LnvTonalPalette)`).
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT (NULL or size too small).
 */
LNV_API LnvResult lnv_color_hct_palette_from_seed(LnvColor8 seed, LnvTonalPalette *out_palette);
```

- **误差与测试门禁（`T6-FX-01` 实现 PR 必带）**：sRGB↔Oklab 往返误差 `<= 1` LSB（0..255）；`lnv_color_contrast_ratio(black, white) == 21.0f`（容差 `1e-3f`）；非有限输入（NaN/Inf）不崩溃且输出有限值；`lnv_corner_smoothing_to_exponent` 单调非减，且与精确 Figma 三次贝塞尔平滑圆角配合 `L_eff = (1 + s) * R` 采样比对时最大对称 Hausdorff 偏差在 `s = 0.6` 为 `<= 1.65%` of `R`、在 `s ∈ [0, 1]` 全域为 `<= 1.81%` of `R`（PR `#386` 加密抽样实测）；`lnv_corner_shape_from_css_superellipse` 覆盖 `K=1/2/0/-1/-inf/+inf/NaN` 映射；`T6-FX-01` 的渐变色空间测试覆盖 `SRGB` / `LINEAR` / `OKLAB` / `OKLCH`。

### 2.3 `T6-FX-02` 路径运算精确公共 API（#57，归 `Lunivect::Core`，见 OQ-7）

> **`T6-FX-02` 精确 C API 定稿区（本 PR 待 Claude 复审批准后方可编写实现代码）**：所有新增符号标注 `@stability experimental`；无新运行时依赖（Clipper2 原仓库已归档，布尔与偏移运算优先纯 C17 自研）；严守模块依赖方向（`core/path_ops.h` 不反向 `#include render2d.h`）。

1. **`FX02-OQ-1` 定案（选项 B，Claude，2026-12-22）**：将 `LnvFillRule`、`LnvStrokeAlign`、`LnvStrokeCap`、`LnvStrokeJoin` 四组 typedef 与宏原样从 `include/lunivect/render2d.h` 下沉到 `include/lunivect/core/path.h`（保留 `@stability stable` 与原序数；`render2d.h` 已包含 `core/path.h`，对调用方源码与 ABI 100% 兼容；`LnvStroke` 仍留在 `render2d.h`）。`core/path_ops.h` 直接复用它们，不再另设 `LnvPathOps*` 别名。
2. 新增 `include/lunivect/core/path_ops.h`（`@stability experimental`），提供 SVG 导入、Lottie Merge Paths（未来扩展）、沿路径运动（#45）、修剪路径（§5.2）、同拓扑变形（决策 K）与矢量工具共用的基础几何运算：

```c
/* include/lunivect/core/path_ops.h (@stability experimental) */
#ifndef LUNIVECT_CORE_PATH_OPS_H
#define LUNIVECT_CORE_PATH_OPS_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/path.h" /* reuses LnvPathVerb, LnvPathData, lnv_path_validate,
                                 * LnvFillRule, LnvStrokeAlign, LnvStrokeCap, LnvStrokeJoin */

LNV_EXTERN_C_BEGIN

#define LNV_PATH_OPS_MAX_VERBS          65536u
#define LNV_PATH_OPS_MAX_POINTS         262144u
#define LNV_PATH_OPS_MAX_OUTPUT_POINTS  524288u /* limits output point_count */
#define LNV_PATH_OPS_MAX_DASHES         64u     /* shared with Render2D §5.2 LnvCanvasStroke */
#define LNV_PATH_OPS_MAX_POLY_SIDES     1024u
#define LNV_PATH_OPS_COORD_LIMIT        1048576.0f /* |x|, |y| <= 2^20; quantized at 1/1024 */
#define LNV_PATH_OPS_DEFAULT_TOLERANCE  0.25f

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
 * On failure, existing buffers are freed and `*out_path` is reset to empty.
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

typedef struct LnvPathSample {
    LnvVec2 position;
    LnvVec2 tangent;              /* unit tangent; (1,0) for degenerate zero-length path */
} LnvPathSample;

typedef struct LnvPathPolygonDesc {
    uint32_t size;                /* = sizeof(LnvPathPolygonDesc) */
    LnvVec2 center;               /* finite */
    float radius;                 /* > 0, finite */
    uint32_t sides;               /* 3..LNV_PATH_OPS_MAX_POLY_SIDES */
    float rotation_rad;           /* finite; y-down, 0 = +x, increasing clockwise on screen */
    float corner_radius;          /* >= 0, finite; clamped to max supported by adjacent edges */
} LnvPathPolygonDesc;

typedef struct LnvPathStarDesc {
    uint32_t size;                /* = sizeof(LnvPathStarDesc) */
    LnvVec2 center;               /* finite */
    float outer_radius;           /* > 0, finite */
    float inner_radius;           /* >= 0 and <= outer_radius, finite */
    uint32_t points;              /* 3..LNV_PATH_OPS_MAX_POLY_SIDES */
    float rotation_rad;           /* finite; y-down, first outer vertex at rotation_rad */
    float corner_radius;          /* >= 0, finite; clamped to max supported by adjacent edges */
} LnvPathStarDesc;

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

LNV_INLINE LnvPathOwned lnv_path_owned_default(void);
LNV_INLINE LnvPathStrokeDesc lnv_path_stroke_desc_default(void);
LNV_INLINE LnvPathPolygonDesc lnv_path_polygon_desc_default(void);
LNV_INLINE LnvPathStarDesc lnv_path_star_desc_default(void);
LNV_INLINE LnvPathArcDesc lnv_path_arc_desc_default(void);

/** Return a non-owning LnvPathData view over `owned` (valid until mutated or freed).
 * @thread any-thread @ownership Borrows `owned`. @return LnvPathData value. */
LNV_INLINE LnvPathData lnv_path_owned_data(const LnvPathOwned *owned);

/** Release arrays inside `owned` and reset fields to empty. Safe on zeroed/empty structs.
 * @thread any-thread @ownership Releases buffers allocated with `owned->alloc`. */
LNV_API void lnv_path_owned_free(LnvPathOwned *owned);

/**
 * Boolean op (UNION / DIFF / INTERSECT / XOR) using self-authored fixed-point scanline/winding
 * algorithm (`|coord| <= 2^20`, step `1/1024`) on segments flattened within `tolerance` (path
 * units; 0 -> 0.25f; negative or non-finite -> LNV_ERR_INVALID_ARGUMENT).
 * Output contains MOVE/LINE/CLOSE only, non-self-intersecting contours with fixed y-down winding
 * (outer CW / positive signed area, holes CCW / negative signed area) and fill_rule = LNV_FILL_NONZERO
 * (identical coverage under LNV_FILL_EVEN_ODD).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_boolean(const LnvAllocator *alloc,
                                   const LnvPathData *a,
                                   LnvFillRule a_rule,
                                   const LnvPathData *b,
                                   LnvFillRule b_rule,
                                   LnvPathBoolOp op,
                                   float tolerance,
                                   LnvPathOwned *out_path);

/**
 * Isotropic inward/outward path offset (`distance > 0` expands, `< 0` shrinks).
 * Output geometry, fixed-point range, winding, and `fill_rule` match `lnv_path_boolean`.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_offset(const LnvAllocator *alloc,
                                  const LnvPathData *path,
                                  LnvFillRule fill_rule,
                                  float distance,
                                  LnvStrokeJoin join,
                                  float miter_limit,
                                  float tolerance,
                                  LnvPathOwned *out_path);

/**
 * Convert a stroked path (align/cap/join/dash) into a filled outline path.
 * Output geometry, fixed-point range, winding, and `fill_rule` match `lnv_path_boolean`.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_stroke_to_outline(const LnvAllocator *alloc,
                                             const LnvPathData *path,
                                             const LnvPathStrokeDesc *desc,
                                             LnvPathOwned *out_path);

/**
 * Simplify per contour via Ramer-Douglas-Peucker (`epsilon >= 0`, finite).
 * Input curves are flattened at tolerance `epsilon / 4` (or `0.25f` when `epsilon == 0`); output
 * is a polyline (MOVE/LINE/CLOSE) keeping closed contours closed. `epsilon == 0` removes only
 * duplicate and collinear vertices.
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_simplify(const LnvAllocator *alloc,
                                    const LnvPathData *path,
                                    float epsilon,
                                    LnvPathOwned *out_path);

/**
 * Copy `path`, flatten it once within `tolerance` (0 -> 0.25f; negative/non-finite -> INVALID_ARGUMENT),
 * and cache cumulative arc lengths (plus original curve segments for exact de Casteljau splitting).
 * `*out_measure = NULL` on failure.
 * @thread any-thread (immutable after creation; concurrent reads across threads are safe).
 * @ownership Caller owns `*out_measure`; free with `lnv_path_measure_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_measure_create(const LnvAllocator *alloc,
                                          const LnvPathData *path,
                                          float tolerance,
                                          LnvPathMeasure **out_measure);

/** Destroy `measure` (NULL is a no-op). @thread any-thread (after all concurrent reads stop). */
LNV_API void lnv_path_measure_destroy(LnvPathMeasure *measure);

/** Return total arc length over all contours (0.0f for NULL or empty measure).
 * @thread any-thread (immutable). @ownership Borrows `measure`. @return Total arc length. */
LNV_API float lnv_path_measure_length(const LnvPathMeasure *measure);

/**
 * Sample position and unit tangent at arc-length `distance` in O(log n).
 * Finite `distance` is clamped to `[0, length]`; non-finite `distance` returns LNV_ERR_INVALID_ARGUMENT.
 * @thread any-thread (immutable). @ownership Borrows `measure`, writes `*out_sample`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_path_measure_sample(const LnvPathMeasure *measure,
                                          float distance,
                                          LnvPathSample *out_sample);

/**
 * Extract sub-path over `[start_distance, end_distance]` by splitting the ORIGINAL curves
 * (de Casteljau), NOT the flattened polyline. Non-finite distances return LNV_ERR_INVALID_ARGUMENT;
 * finite `start_distance >= end_distance` yields an empty result (or no-op when `append == true`).
 * When `append == true`, appends onto existing `*out_path` (must match `measure`'s allocator or
 * be empty; otherwise LNV_ERR_INVALID_ARGUMENT); when `false`, overwrites reusing capacity.
 * @thread any-thread (immutable). @ownership Caller owns `*out_path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_measure_segment(const LnvPathMeasure *measure,
                                           float start_distance,
                                           float end_distance,
                                           bool append,
                                           LnvPathOwned *out_path);

/**
 * Linearly interpolate (or extrapolate) two paths with identical verb topology.
 * Accepts ANY finite `t` (supports overshoot springs/back-easing); non-finite `t` or mismatched
 * verb sequence returns LNV_ERR_INVALID_ARGUMENT (and resets `*out_path` to empty per contract).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_interpolate(const LnvAllocator *alloc,
                                       const LnvPathData *a,
                                       const LnvPathData *b,
                                       float t,
                                       LnvPathOwned *out_path);

/** Construct regular N-gon path (y-down, first vertex at `rotation_rad`; `corner_radius` clamped).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY. */
LNV_API LnvResult lnv_path_make_polygon(const LnvAllocator *alloc,
                                        const LnvPathPolygonDesc *desc,
                                        LnvPathOwned *out_path);

/** Construct star polygon path (y-down, first outer vertex at `rotation_rad`; `corner_radius` clamped).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY. */
LNV_API LnvResult lnv_path_make_star(const LnvAllocator *alloc,
                                     const LnvPathStarDesc *desc,
                                     LnvPathOwned *out_path);

/**
 * Construct open arc, pie sector, or annular donut sector (cubic Bezier arcs <= 90 deg).
 * `inner_radius >= radius` or (`!closed_sector && inner_radius > 0`) returns LNV_ERR_INVALID_ARGUMENT.
 * Closed sector with `|sweep_angle_rad| >= 2*pi` produces a full circle or annulus (opposite winding).
 * @thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_path_make_arc(const LnvAllocator *alloc,
                                    const LnvPathArcDesc *desc,
                                    LnvPathOwned *out_path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_PATH_OPS_H */
```

- **非目标与约束**：
  1. **非目标（1.x）**：保留二次/三次曲线的布尔运算、偏移与描边转轮廓；1.0 均按 `tolerance` 展平输出 `MOVE`/`LINE`/`CLOSE`。Lottie Polystar 按切线比例定义的“圆度”与 `corner_radius` 语义不同，由 Lottie 导入器自行构造，后续如有需要再经 `size` 尾部扩展。
  2. **实现策略（自研优先）**：Clipper2 原仓库已归档，布尔与偏移运算优先纯 C17 自研（`|coord| <= 2^20`、量化步长 `1/1024` 定点整数交点 + 绕数/偶奇判定 + 配 `fuzz_path_ops`）；超出坐标范围返回 `LNV_ERR_LIMIT_EXCEEDED`；若后续在自交退化用例上证明需要引入第三方库，再另开 ADR 评估。
  3. **硬上限与内存安全**：输入 `verb_count <= 65536`、`point_count <= 262144`、输出点数上限 `LNV_PATH_OPS_MAX_OUTPUT_POINTS = 524288`（超限返回 `LNV_ERR_LIMIT_EXCEEDED`）；所有尺寸计算走 `lnv_mul_overflow_size` / `lnv_add_overflow_size`；`NULL`/畸形/非有限参数或负 `tolerance` 返回 `LNV_ERR_INVALID_ARGUMENT`；失败释放并重置 `*out_path` 为空，`*out_measure` 置 `NULL`。
  4. **测试门禁（`T6-FX-02` 实现 PR 必带）**：
     - 布尔运算 fuzz 判定依据：随机取离边足够远的采样点断言 `inside(out) == op(inside(a), inside(b))`（不只检查不崩溃），覆盖 4 种操作、洞与重叠共线边界；
     - 偏移：输出顶点到输入路径的距离落在 `|distance| ± tolerance` 之内，覆盖退化收零；
     - 描边：对齐/端点/拐角/虚线（与 `LNV_PATH_OPS_MAX_DASHES` 统一）；
     - 化简：曲线按 `epsilon / 4` 展平、误差上界、`epsilon == 0` 仅去重复与共线点、闭合轮廓保持闭合；
     - 测量与片段：各分段长度之和等于总长；`segment(0, length)` 长度等于原路径长度且保留原曲线动词（非折线）；非有限距离返回 `LNV_ERR_INVALID_ARGUMENT`；
     - 插值：`t = 0` 与 `t = 1` 与输入逐点相等，`t = 1.5` 线性外推，拓扑不匹配返回 `LNV_ERR_INVALID_ARGUMENT`；
     - 零分配稳态测试：计数分配器验证第二次相同规模调用 `interpolate` 与 `segment` 分配次数均为 `0`；
     - 溢出与 fuzz：`lnv_mul_overflow_size`/`lnv_add_overflow_size` 覆盖、`fuzz_path_ops` 接入 CI；同步修正 `include/lunivect/core/shape_params.h` 注释中的 `3.1% / 9.0%` 为 `1.65% / 1.81%`。

---

## 3. Render2D 图层滤镜链、样式、光效与内置效果库

### 3.1 `LnvCanvasLayer` 尾部扩展（RFC-0021 §4.2）

在既有 `LnvCanvasLayer` 末尾按 `size` 门禁追加字段（既有调用方 `size` 较小则所有新字段取零值默认，保持 100% 向后兼容）：

```c
#define LNV_FILTER_MAX_KERNEL_DIM    7u
#define LNV_LUT3D_MAX_DIM            65u
#define LNV_LUT3D_MAX_FILE_BYTES     (16u * 1024u * 1024u)

/* filters / filter_count: exact API in §3.2.1. */

/* Appended tail fields on LnvCanvasLayer (guarded by layer->size):
 *   const LnvFilterOp *filters;                 // NULL = none (#1, #34-#37, #40, #49, #50, #55)
 *   uint32_t filter_count;                      // 0..LNV_CANVAS_MAX_LAYER_FILTERS
 *   const struct LnvLayerMaskDesc *masks;       // NULL = none (#1, #15, #53)
 *   uint32_t mask_count;                        // 0..8
 *   uint64_t feedback_key;                      // 0 = none; persistent trail key (#41)
 *   float feedback_decay;                       // [0, 1); retention factor per frame (#41)
 *   const struct LnvMat4 *transform3d;          // NULL = 2D; 4x4 perspective transform (#17, #61)
 *   uint32_t flags3d;                           // PRESERVE_3D | BACKFACE_HIDDEN (#61)
 *   const struct LnvMeshWarpDesc *mesh_warp;    // NULL = none (#54)
 */
```

**借用指针与 GPU 资源生命周期**：
- `LnvCanvasLayer` 尾部的 `filters` / `masks` / `transform3d` / `mesh_warp` 以及 `LnvCanvasBackdrop.filters` 均为调用期借用指针，**在 `push_layer` / `draw_backdrop` 调用当下即深拷贝参数阵列进命令缓冲**，调用返回后调用方即可释放栈/临时内存。
- 滤镜引用的 GPU 资源（置换贴图、3D LUT 纹理、自定义着色器、图案图片）**必须存活至该帧提交（`lnv_render2d_end` / `lnv_gpu_end_frame`）结束**；若帧提交前资源句柄已失效/销毁，以 canvas 粘性错误报告（`LNV_ERR_STALE_HANDLE`）并跳过对应绘制，严禁悬空解引用或崩溃。

### 3.2 统一滤镜操作 `LnvFilterOp`

所有数组元素结构均不带 `size`（RFC-0021 §3 第 ③ 类），显式保留扩展位。`@stability experimental`：

- **模糊族**：
  - `LNV_FILTER_GAUSSIAN_BLUR`（A，Rev 2 修订）：`sigma_x`, `sigma_y`（`[0, 64]` px，支持非对称 σ），`tile_mode`（`CLAMP` / `REPEAT` / `MIRROR` / `DECAL`，#40）；半径固定且 `sigma_x == sigma_y` 时可走 dual-Kawase 金字塔（σ ≤ 6 px 两遍分离高斯），**半径在动画中或 `sigma_x != sigma_y` 时一律走“降采样至工作 σ ≤ 4–6 px 再分离高斯”**（避免 HDR 高光跳变）。Smol Gaussian（4σ + B 样条放大）放 1.x。
  - `LNV_FILTER_DIRECTIONAL_BLUR`（#34）：`angle_rad`, `radius_px`。
  - `LNV_FILTER_RADIAL_BLUR`（#34）：`center`, `strength`, `mode`（`ZOOM` / `SPIN`）。
  - `LNV_FILTER_PROGRESSIVE_BLUR`（#35）：`max_sigma_px`，`mask_gradient`（线性/径向/自定义 R8 蒙版）控制局部模糊强度（图层与背景滤镜均支持）。
- **阴影与发光族**（D）：
  - `LNV_FILTER_DROP_SHADOW` / `LNV_FILTER_INNER_SHADOW`：`offset_x/y`, `blur_sigma`, `spread_px`, `color`（RGBAf，允许强度 > 1 供 HDR 发光）。
  - `LNV_FILTER_OUTER_GLOW` / `LNV_FILTER_INNER_GLOW`：支持与加色混合组合；任意形状用 `R8` 单通道掩膜按 `(形状哈希, scale, σ)` 缓存，内阴影/内发光复用反转掩膜。
- **色彩与色调族**（E, #37, #40, #50，Rev 2 补充）：
  - `LNV_FILTER_COLOR_MATRIX`：`float m[20]`（4×5 W3C `feColorMatrix`，亮度权重 `0.213 / 0.715 / 0.072`；前解预乘、后重预乘截断）；内置**色盲模拟校对视图**矩阵预设（protanopia / deuteranopia / tritanopia）。
  - `LNV_FILTER_HSL_ADJUST`（#40）：`hue_deg`, `saturation`, `lightness`（非线性，颜色矩阵无法替代）。
  - `LNV_FILTER_TONE_CURVE`（#37）：色阶（in/out min/max + gamma）、按通道 1D LUT（256 项）、`colorize`（着色）、`alpha_threshold`（阈值蒙版，供 #65 粘液融合共用）。
  - `LNV_FILTER_COLOR_EXT`（#50）：棕褐色（sepia）、自然饱和度（vibrance）、曝光（exposure）、色温/色调（temperature/tint）、通道混合器（channel mixer）、色调分离（posterize）、双色调/三色调（duotone/tritone）、反相（invert）、**选择性调色**（按色相区间调整，含“黑白”六色权重转灰）、**三段色彩平衡**（shadows/midtones/highlights）、阴影/高光恢复（局部色调映射，低优）。
  - `LNV_FILTER_CHROMA_KEY`（Rev 2）：色度抠像（关键色、相似度、羽化、溢色抑制，供视频剪辑使用）。
  - `LNV_FILTER_LUT3D`（#37）：`.cube` 解析后上传 3D 纹理（维度 `2..65`，文件上限 `16 MiB`）；解析器独立归属 `src/render2d/` 或 `src/ext/` 并配 `fuzz_cube_lut`（禁止越界与 NaN/Inf）。
- **滤镜链插值与开关规则（Rev 2）**：两种状态的滤镜列表长度或种类不同时，用恒等默认值补齐后逐项插值（CSS / Unity USS 规则）；效果“开关”类参数切换着色器变体、不可动画化，文档明确应动画化强度参数而非开关。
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

### 3.2.1 `T6-FX-03` 第 1 部分：精确 C API（2026-12-22 审定）

第 1 部分包含：滤镜链本身、高斯模糊（四种边缘模式）、投影与外发光、内阴影与内发光、颜色矩阵、膨胀与腐蚀。§3.2 列出的其余滤镜在后续部分按同样方式追加新的 `LNV_FILTER_*` 种类，放进 `LnvFilterOp::u` 的预留空间，不改变结构大小。

```c
/* ---- Layer filters (RFC-0029 §3.2, T6-FX-03; @stability experimental) ------------------------ */

#define LNV_CANVAS_MAX_LAYER_FILTERS 16u
#define LNV_FILTER_MAX_SIGMA_PX 256.0f     /* larger values are clamped after scaling to pixels */
#define LNV_FILTER_MAX_RADIUS_PX 64.0f     /* spread and morphology radius; clamped the same way */

/** What a LnvFilterOp does and which member of `u` it uses. @stability experimental */
typedef uint32_t LnvFilterKind;
#define LNV_FILTER_NONE 0u                 /* passes the image through */
#define LNV_FILTER_GAUSSIAN_BLUR 1u        /* u.blur */
#define LNV_FILTER_DROP_SHADOW 2u          /* u.shadow: shadow or outer glow behind the image */
#define LNV_FILTER_INNER_SHADOW 3u         /* u.shadow: shadow or glow inside the image's own shape */
#define LNV_FILTER_COLOR_MATRIX 4u         /* u.matrix */
#define LNV_FILTER_MORPHOLOGY 5u           /* u.morphology */

/** What a blur reads outside the image. @stability experimental */
typedef uint32_t LnvFilterTileMode;
#define LNV_FILTER_TILE_DECAL 0u           /* transparent: the edge fades out and the result grows */
#define LNV_FILTER_TILE_CLAMP 1u           /* the edge pixels repeat; the result keeps the image's size */
#define LNV_FILTER_TILE_MIRROR 2u          /* the image is reflected; keeps its size */
#define LNV_FILTER_TILE_REPEAT 3u          /* the image repeats; keeps its size */

/** Parameters of LNV_FILTER_GAUSSIAN_BLUR. @stability experimental */
typedef struct LnvFilterBlur {
    float sigma_x, sigma_y;                /* standard deviation in DIP, >= 0 (CSS blur() radius) */
    LnvFilterTileMode tile_mode;
} LnvFilterBlur;

#define LNV_FILTER_SHADOW_ONLY 0x1u        /* draw the shadow without the image that casts it */

/** Parameters of LNV_FILTER_DROP_SHADOW and LNV_FILTER_INNER_SHADOW. @stability experimental */
typedef struct LnvFilterShadow {
    LnvVec2 offset;                        /* DIP, in the current transform */
    float sigma;                           /* DIP, >= 0; half of a CSS or Figma "blur" value */
    float spread;                          /* DIP; grows (or, if negative, shrinks) the shadow's shape */
    LnvColor8 color;
    float intensity;                       /* 0..1000; scales the colour, not its alpha: > 1 glows */
    uint32_t flags;                        /* LNV_FILTER_SHADOW_ONLY (drop shadow only) */
} LnvFilterShadow;

/** Parameters of LNV_FILTER_COLOR_MATRIX. @stability experimental */
typedef struct LnvFilterColorMatrix {
    float m[20];                           /* 4 rows (r, g, b, a) of 5: r, g, b, a, offset (0..1); as feColorMatrix */
} LnvFilterColorMatrix;

/** Parameters of LNV_FILTER_MORPHOLOGY. The element is a rectangle. @stability experimental */
typedef struct LnvFilterMorphology {
    float radius_x, radius_y;              /* DIP; > 0 dilates, < 0 erodes; both must have the same sign */
} LnvFilterMorphology;

/** One step of a layer's filter chain. Fixed size: new kinds fit into `reserved`. @stability experimental */
typedef struct LnvFilterOp {
    LnvFilterKind kind;
    uint32_t flags;                        /* reserved, must be 0 */
    union {
        LnvFilterBlur blur;
        LnvFilterShadow shadow;
        LnvFilterColorMatrix matrix;
        LnvFilterMorphology morphology;
        float reserved[24];
    } u;
} LnvFilterOp;

typedef struct LnvCanvasLayer {
    /* ... size, bounds, opacity, blend ... */
    const LnvFilterOp *filters;      /* applied to the finished layer in order, before opacity and blend; copied */
    uint32_t filter_count;           /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
} LnvCanvasLayer;

LNV_INLINE LnvCanvasLayer lnv_canvas_layer_default(void);
LNV_INLINE LnvFilterOp lnv_filter_blur(float sigma);
LNV_INLINE LnvFilterOp lnv_filter_drop_shadow(LnvVec2 offset, float sigma, LnvColor8 color);
LNV_INLINE LnvFilterOp lnv_filter_inner_shadow(LnvVec2 offset, float sigma, LnvColor8 color);
LNV_INLINE LnvFilterOp lnv_filter_color_matrix(const float m[20]);
LNV_INLINE LnvFilterOp lnv_filter_saturate(float amount);
LNV_INLINE LnvFilterOp lnv_filter_gain_offset(float gain, float offset);
```

`LnvRender2DStats` 尾部增加 `filter_passes`。CMake 选项 `LNV_RENDER2D_FILTERS`（默认 ON）关闭时不编译着色器与实现，带滤镜的 `push_layer` 记录 `LNV_ERR_UNSUPPORTED`。

**语义**

- 每一步作用在上一步的结果上（与 CSS `filter` 相同）：第二个投影也从第一个投影落下。什么都不改变的步骤会被去掉；全部去掉后就是普通图层。
- 长度以 DIP 计，随当前变换与内容缩放换算成像素；偏移随变换旋转。`sigma_x != sigma_y` 时，非直角旋转下两个 σ 沿目标的坐标轴，不随图层倾斜。换算后超过 `LNV_FILTER_MAX_SIGMA_PX`（256）或 `LNV_FILTER_MAX_RADIUS_PX`（64）时截断，不报错。
- 裁剪不影响可见像素：裁剪区之外（包括屏幕之外）的内容仍然参与模糊和阴影。每一步只计算可见或后续步骤要读的部分。
  - 例外：`bounds` 为空、链里又有 `CLAMP`、`MIRROR` 或 `REPEAT` 模糊时，重复边缘需要一条确定的边，这时取父级的裁剪区，它外面的内容不参与整条链。要避免这一点就设置 `bounds`。
  - `bounds` 按目标像素的外接矩形取边，旋转的图层也是这样。
  - `bounds` 为空时，离屏纹理要装下一切能影响结果的内容；已知范围时应当设置 `bounds`，省显存。
- 需要的范围超过一张纹理的上限时，优先保留可见区域，舍弃模糊最外圈或偏移极大的阴影的来源。
- 变换溢出成无穷大或 NaN 时，图层按空图层处理，不影响画布上的其他内容。
- 模糊和阴影直接作用于目标存储的数值，与混合一致：UNORM 目标是 sRGB 编码值，线性目标是线性光。颜色矩阵在两种目标上含义相同：未预乘的 sRGB 编码值。
- `spread` 按矩形结构元素膨胀或腐蚀。内阴影的 `spread` 为正时阴影变厚。
- `intensity` 只放大颜色，不改变 alpha；大于 1 时在 8 位目标上接近加色发光，在浮点目标上保留大于 1 的值。
- 里面什么都没画的图层保持为空，不产生任何通道。

**与本 RFC 初稿不同的决定**

1. **模糊只用一种算法**：在两个方向上各自降采样到 σ ≤ 5 个网格单元，再做可分离高斯，由读取它的通道双线性放大（链的最后一步由父画布直接放大，不多花一个全尺寸通道）；降采样和放大自身引入的方差从 σ 中扣除。初稿的"固定半径用 dual-Kawase、动画中换算法"会在切换时跳变，也要维护两套着色器。与完整高斯卷积逐像素比较，σ 从 0.3 到 40 的误差不超过 3/255。
2. **`LNV_FILTER_MAX_SIGMA_PX` 从 64 提高到 256**：在降采样网格上，大 σ 不比小 σ 贵；64 px 在 3 倍屏上只有约 21 DIP。
3. **外发光、内发光不设单独的种类**：就是偏移为 0 的投影、内阴影。
4. **去掉 `LnvLayerFilterChain`**：指针加数量已经够用。
5. **没有做"阴影缓存"**：静态界面在按需渲染下不重画。圆角矩形的阴影请用已有的解析阴影，它不需要任何通道；`LNV_FILTER_DROP_SHADOW` 用于任意形状。实测的瓶颈是 Vulkan 后端在 Adreno 上每个通道的 CPU 开销（KI-302），先解决它，再看是否需要缓存。

**浮点目标**：滤镜通道只写纹理的一部分，其余部分保留显存里的旧内容。双线性采样在区域边缘会以权重 0 读到它们，旧内容若是 NaN，结果就是 NaN。所以目标是 `RGBA16_FLOAT` 时，通道开始前先清零；8 位目标不需要，也不清（24 张卡片时清零多花约 0.2 ms）。

**纹理复用**：滤镜通道与图层自己的纹理在读完之后，可以被同一画布中**执行顺序更晚**的通道再次使用。通道按 `sort_key` 从大到小执行、相同时按记录顺序，所以只有 `sort_key` 不大于释放者的新通道才能取用；记录得更晚但嵌套更深的图层会先执行，不能取用。

### 3.2.2 `T6-FX-03` 第 2 部分：精确 C API（2026-12-22 审定）

第 2 部分包含：调色表（曲线、渐变映射、三维表）、描边、渐隐、噪点。它们是 `LnvFilterOp` 的新种类，规则与 §3.2.1 相同。

```c
#define LNV_FILTER_COLOR_LUT 6u            /* u.lut: tone curves, gradient maps, 3D look-up tables */
#define LNV_FILTER_OUTLINE 7u              /* u.outline: a line of even width along the image's shape */
#define LNV_FILTER_FADE 8u                 /* u.fade: opacity that changes along a line */
#define LNV_FILTER_NOISE 9u                /* u.noise: grain */

typedef uint32_t LnvFilterLutMode;
#define LNV_FILTER_LUT_CURVES 0u           /* W x 1: r, g, b and a each go through their own channel */
#define LNV_FILTER_LUT_GRADIENT 1u         /* W x 1: the brightness of a pixel picks its colour */
#define LNV_FILTER_LUT_CUBE 2u             /* N*N x N, N <= 65: N slices side by side; red grows to the right within
                                            * a slice, green downwards, blue from slice to slice (.cube file order) */
typedef struct LnvFilterLut {
    LnvGpuTexture texture;                 /* 2D, SAMPLED, filterable and not _SRGB; borrowed as in lnv_canvas_draw_texture */
    LnvFilterLutMode mode;
    float amount;                          /* 0 = unchanged .. 1 = the table's colour; clamped */
    LnvFilterCode code;                    /* lnv_filter_color_lut_code; 2026-12-31, below */
} LnvFilterLut;

#define LNV_FILTER_OUTLINE_ONLY 0x1u       /* draw the line without the image */
typedef struct LnvFilterOutline {
    float outer, inner;                    /* width outside and inside the edge in DIP, >= 0 */
    LnvColor8 color;
    uint32_t flags;                        /* LNV_FILTER_OUTLINE_ONLY */
    LnvFilterCode code;                    /* lnv_filter_outline_code */
} LnvFilterOutline;

typedef struct LnvFilterFade {
    LnvVec2 from, to;                      /* DIP, in the current transform */
    float from_opacity, to_opacity;        /* 0..1, clamped; also hold before `from` and after `to` */
} LnvFilterFade;

#define LNV_FILTER_NOISE_COLOR 0x1u        /* independent noise in r, g and b instead of grey */
typedef struct LnvFilterNoise {
    float amount;                          /* 0..1, clamped: components change by at most amount / 2 */
    float size;                            /* grain size in DIP; at least one pixel */
    uint32_t seed;
    uint32_t flags;                        /* LNV_FILTER_NOISE_COLOR */
} LnvFilterNoise;

LNV_INLINE LnvFilterOp lnv_filter_duotone(LnvColor8 dark, LnvColor8 light);   /* a colour matrix */
LNV_INLINE LnvFilterOp lnv_filter_color_lut(LnvGpuTexture texture, LnvFilterLutMode mode);
```

**用到才带（2026-12-31，`docs/decisions/2026-12-31-widget-groups.md`）**：查找表、轮廓、辉光的着色器和画它们的代码各在自己的源文件里，只有用到的程序才带。做法是参数末尾的 `code`：

```c
typedef const void *(*LnvFilterCode)(void);
LNV_API const void *lnv_filter_color_lut_code(void);
LNV_API const void *lnv_filter_outline_code(void);
LNV_API const void *lnv_filter_bloom_code(void);
```

- `lnv_filter_color_lut()`、`lnv_filter_outline()`、`lnv_filter_bloom()` 会填好它，照旧用就行。自己逐个填字段的，和 `metagen` 生成的静态表，写上函数名；函数的地址在 C 里是常量，用 DLL 时也是。
- 没有填，或者填了别的滤镜的，返回 `LNV_ERR_INVALID_ARGUMENT`，错误信息说是哪个函数没有用。
- 界面比较两个滤镜是不是一样时不看 `code`：同一个函数在库里和在用 DLL 的程序里地址不同。
- 布局的运行时能读到任何滤镜，所以用布局文件的程序三样都带。形态和噪点没有拆：前者带 `spread` 的阴影也用，后者内置主题的毛玻璃在用。

### 3.2.3 `T6-FX-03b` `.cube` 调色表解析器：精确 C API（Claude 审定，2026-12-22）

纯 CPU 解析（不触碰 GPU，独立源文件 `src/render2d/cube_lut.c`，静态链接时不调用则不链接），输出可直接上传为 `LNV_GPU_FORMAT_RGBA16_FLOAT` 纹理（各后端均支持线性采样）并传给 `LNV_FILTER_COLOR_LUT` 的像素缓冲：

```c
#define LNV_CUBE_LUT_MAX_FILE_BYTES (16u * 1024u * 1024u) /* 16 MiB */
#define LNV_CUBE_LUT_MAX_1D_SIZE    4096u                 /* larger 1D tables resampled to 4096 */
#define LNV_CUBE_LUT_MIN_3D_SIZE    2u
#define LNV_CUBE_LUT_MAX_3D_SIZE    65u                   /* matches LNV_FILTER_LUT_CUBE limit */
#define LNV_CUBE_LUT_TITLE_MAX      256u                  /* UTF-8 bytes including NUL */

/** Parsed .cube look-up table ready to upload as RGBA16_FLOAT for LNV_FILTER_COLOR_LUT. @stability experimental */
typedef struct LnvCubeLut {
    const LnvAllocator *alloc;     /* filled by lnv_cube_lut_parse; do not modify (used by lnv_cube_lut_free) */
    uint16_t *pixels;              /* RGBA16_FLOAT (4 x IEEE 754 binary16 per texel), width * height * 8 bytes */
    size_t byte_size;              /* = (size_t)width * height * 8u */
    uint32_t width;                /* 1D: 2..4096 (4096 if domain != [0,1]); 3D: N*N */
    uint32_t height;               /* 1D: 1;       3D: N (2..65; 65 if domain != [0,1]) */
    LnvFilterLutMode mode;         /* LNV_FILTER_LUT_CURVES (1D) or LNV_FILTER_LUT_CUBE (3D) */
    LnvGpuFormat format;           /* always LNV_GPU_FORMAT_RGBA16_FLOAT */
    char title[LNV_CUBE_LUT_TITLE_MAX]; /* optional validated UTF-8 TITLE (empty if absent/invalid), NUL-terminated */
} LnvCubeLut;

LNV_INLINE LnvCubeLut lnv_cube_lut_default(void);

/**
 * Parse an Adobe/Resolve .cube LUT from memory without touching the GPU.
 * Supports TITLE (invalid UTF-8 dropped to empty), LUT_1D_SIZE, LUT_3D_SIZE, DOMAIN_MIN/MAX,
 * LUT_1D_INPUT_RANGE, LUT_3D_INPUT_RANGE, comments ('#'), blank lines, LF/CRLF/CR endings, and
 * leading UTF-8 BOM. Float parsing uses lnv_parse_f64 (ASCII-only, locale-independent); finite
 * values are clamped to [-65504, 65504] on read before interpolation/half-float conversion.
 * Output size: when domain is [0,1], keeps raw size (1D > 4096 resampled down to 4096); when
 * domain is not [0,1], resamples 1D to 4096 entries and 3D to 65^3.
 * 1D tables emit an identity alpha ramp so LNV_FILTER_LUT_CURVES leaves alpha unchanged.
 * Errors include the 1-based line number in `lnv_context_last_error(ctx)`.
 * @param ctx Context receiving error messages (required).
 * @param alloc Allocator for `out_lut->pixels` and scratch buffers (NULL uses `ctx`'s allocator).
 * @param data Borrowed input bytes.
 * @param data_size Length in bytes (must be 1..LNV_CUBE_LUT_MAX_FILE_BYTES).
 * @param out_lut Output struct; reset to empty on failure.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (syntax, NaN/Inf, wrong count,
 *         domain/range conflict), LNV_ERR_LIMIT_EXCEEDED (> 16 MiB, 3D size outside 2..65, raw 1D > 65536),
 *         LNV_ERR_UNSUPPORTED (both 1D and 3D present), or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_lut`; release with `lnv_cube_lut_free`. `alloc` must outlive `*out_lut`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_cube_lut_parse(LnvContext *ctx,
                                     const LnvAllocator *alloc,
                                     const void *data,
                                     size_t data_size,
                                     LnvCubeLut *out_lut);

/**
 * Free pixels owned by `lut` and reset it to empty. Safe on NULL or zeroed/empty structs.
 * @ownership Releases `lut->pixels` using `lut->alloc`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API void lnv_cube_lut_free(LnvCubeLut *lut);
```

- **数值上限与输出尺寸**：有限值读入后立即钳制到 `[-65504.0, 65504.0]` 再参与插值与 `RGBA16_FLOAT` 转换，杜绝 `Inf - Inf` 产生 `NaN`；输入含 `NaN` / `Inf` / `-Inf` 直接报 `LNV_ERR_INVALID_DATA` 并写明行号。定义域为 `[0,1]` 时保留原始尺寸（一维 `>4096` 降采样至 `4096`）；定义域不是 `[0,1]` 时一维输出 `4096` 项、三维输出 `65³`。
- **单文件上限与 Fuzz**：文件上限 `16 MiB`；新增 `fuzz_cube_lut` 目标并接入 CI fuzz 列表。
LNV_INLINE LnvFilterOp lnv_filter_outline(float width, LnvColor8 color);
LNV_INLINE LnvFilterOp lnv_filter_fade(LnvVec2 from, LnvVec2 to);
LNV_INLINE LnvFilterOp lnv_filter_noise(float amount);
```

**颜色效果用三种通用机制，不逐个设种类**

§3.2 列出的二十多种颜色效果，都落在下面三种机制里。框架只维护三个着色器，新的风格不需要改框架。

| 机制 | 能做的效果 |
|---|---|
| 颜色矩阵（`LNV_FILTER_COLOR_MATRIX`） | 亮度、对比度、饱和度、色相旋转、灰度、棕褐、反相、着色、双色调、色温与色调、曝光、通道混合、色盲模拟 |
| 一维表（`CURVES`、`GRADIENT`） | 曲线、色阶、伽马、色调分离、阈值、三色调与多色渐变映射；`CURVES` 的 alpha 通道可做 alpha 阈值（先模糊再阈值就是粘液融合） |
| 三维表（`CUBE`） | `.cube` 调色文件；自然饱和度、HSL 调整、选择性调色、三段色彩平衡、黑白六色权重、色度抠像的颜色部分：由应用或工具算好一张表即可 |

`.cube` 解析器与 `fuzz_cube_lut` 是单独的任务 `T6-FX-03b`。

**语义**

- 调色表读写未预乘的 sRGB 编码值，与颜色矩阵相同；相邻两项之间线性插值，三维表是三线性插值。纹理必须能线性过滤，不能是 `_SRGB` 格式；曲线和渐变表只有一行。不满足时返回 `LNV_ERR_INVALID_ARGUMENT`。
- 描边沿图层内容的 alpha 边缘，宽度各方向一致，外角是圆的。水平和竖直边与参考相差不超过 3/255。与精确的几何距离比较，圆最多偏 0.3 像素（均方根 0.07），圆角与斜边最多偏细 0.45 像素（均方根 0.16），尖角、1 像素宽的斜线与单个点最多偏细 0.65 像素（均方根 0.22）。外侧部分在图像后面，图像半透明时会透出来，而且会变细：宽 2 像素的线，在 alpha 为 50% 的图像上约 1.5 像素。想让整体变淡请用图层的 `opacity`。
- 内描边沿着图像结束的地方：一个半透明像素的八个邻居里有空的（alpha 不超过 2/255，到 4/255 渐渐不算），它才算边。所以透明度渐变、照片的颗粒、浅色半透明卡片上的不透明内容，内部都没有边。边上的像素本身有颗粒时，线的内缘会有出入：颗粒在 ±10% 以内时不到 0.2 像素，±40% 时约 0.6 像素。放大的图像边缘有几个像素宽，线会偏细：边缘没有抗锯齿的图，放大 2 倍时约细 0.3 像素，4 倍时约细 1 像素；边缘有抗锯齿的图（多数图标）约细 1.2 和 1.5–3 像素。要给放大的图描边，先按显示尺寸画好。宽度不到两个像素的缝隙，两边像素都没有空出来时，缝隙旁边也没有线：它和半透明卡片上的内容无法区分。
- 描边放在模糊和投影前面。放在后面时，线沿着 alpha 约 3/255 的那一圈走，内容移动一个像素，那一圈的形状就可能变。
- 不均匀缩放时，描边宽度和颗粒大小用平均缩放比例，各方向仍然一致。
- 渐隐的两个端点随变换移动，滚动区域的边缘淡出就是一端一个 `LNV_FILTER_FADE`。
- 噪点只由种子和像素位置决定，各后端逐位相同，跟随变换的原点移动，滚动时不会闪烁；换种子就是动画颗粒。颗粒的边界落在像素中心时（125%、150%、175% 缩放下很常见），着色器把坐标偏移 1/256 个颗粒再取整，结果不随所画的区域变化。
- 描边宽度超过 `LNV_FILTER_MAX_RADIUS_PX`（64 px）时截断。

**与本 RFC 初稿不同的决定**

1. 去掉 `HSL_ADJUST`、`TONE_CURVE`、`COLOR_EXT`、`LUT3D` 四个种类，由上表的三种机制代替。
2. `CHROMA_KEY` 不进第 2 部分：抠像要按颜色改 alpha，而三维表不改 alpha；放到自定义滤镜的内置预设里。
3. 三维表用二维长条纹理，不用三维纹理：RHI 的五个后端都已支持，精度相同，多一次采样。

### 3.3 亮度蒙版与布尔复合蒙版（#53）

`LnvLayerMaskDesc` 支持：
- `source`：`ALPHA`（默认）或 `LUMINANCE`（亮度蒙版，对齐 AE/Lottie 轨道遮罩）或 `GRADIENT`（#15 渐隐边缘）；
- `composite_op`（多层蒙版 1..8）：`UNION`（默认）/ `DIFF` / `INTERSECT` / `XOR`（对齐 CSS `mask-composite`）；
- `feather_px`：矢量解析羽化（#56），沿圆角/路径边缘直接计算解析软边，避免大量柔边图元走离屏模糊。

### 3.4 辉光（`T6-FX-04a`，决策 F / #4 / #33；精确 C API，2026-12-24 审定）

辉光是图层滤镜的一种，和模糊、阴影排在同一条链里，不是 `LnvCanvasLayer` 上单独的指针（`docs/decisions/2026-12-24-T6-FX-04-bloom-is-a-filter.md`）。

```c
#define LNV_FILTER_BLOOM 10u               /* u.bloom: light that the image gives off */

#define LNV_FILTER_BLOOM_ONLY 0x1u         /* draw the light without the image */
typedef struct LnvFilterBloom {
    float radius;                          /* DIP, >= 0: about how far the light is seen */
    float intensity;                       /* 0..1000 (more counts as 1000); 1 = as much light as the image has */
    float threshold;                       /* 0..1, clamped; 0 = everything gives light */
    float soft_knee;                       /* 0..1, clamped: how gradually the light sets in around the threshold */
    LnvColor8 tint;                        /* multiplies the light; white = the colours of the image */
    uint32_t flags;                        /* LNV_FILTER_BLOOM_ONLY */
    LnvFilterCode code;                    /* lnv_filter_bloom_code; see 3.2.2 */
} LnvFilterBloom;

LNV_INLINE LnvFilterOp lnv_filter_bloom(float radius, float intensity);   /* threshold 0, soft_knee 0.5, white */
```

**含义**

- **选择性辉光**：应用把要发光的内容画进带这个滤镜的图层，控件则设置 `filter`。没有逐图元的 `emissive`，也没有单独的“选择性”模式；`threshold` 为 0 时层里的内容全部发光。
- **亮度**是 r、g、b 里最大的一个，未预乘、sRGB 编码，在所有目标格式上含义相同，所以纯蓝和白色一样亮。只有高出阈值的部分发光。`soft_knee` 让光在阈值上下 `threshold · soft_knee` 的范围内逐渐出现。
- **光按目标存储的数值相加**，与模糊、混合一致（§3.2.1）：UNORM 目标是 sRGB 编码值，线性目标是线性光。8 位目标到白色为止，浮点目标保留更亮的值。
- **alpha 不变**：图像旁边的光加在图层背后的内容上，不会把它盖住或变暗。因此在接近白色的背景上几乎看不到光。
- **强度** 1 表示光的总量和图像发光部分的总量相等，散开之后通常显得很淡；霓虹一类的效果用 2～4。
- **半径**按变换的平均缩放换成像素，超过 `LNV_FILTER_MAX_SIGMA_PX` 的按它算。不等比缩放时光仍然是圆的（与描边、噪点一致）。小于 2 像素时光逐渐变弱，0 没有光，所以半径可以连续变化而不跳。
- 需要解预乘的滤镜（颜色矩阵、调色表、噪点）应放在辉光前面：图像旁边的光所在处 alpha 为 0，放在后面会把那里的光去掉。

**算法**（Jimenez，SIGGRAPH 2014）

1. 图像每次缩小一半，共 `n = ceil(log2(1 + R / 2))` 级，`R` 是像素半径，最多 7 级。每级 13 次采样。第一级同时做阈值，并给亮度大于 1 的 2×2 平均值加权 `1 / 亮度`，单个极亮的像素不会引起闪烁。
2. 从最小的一级开始，每级用 3×3 帐篷滤波放大一倍，与上一级求加权平均。最粗的一级按 `log2(1 + R / 2)` 的小数部分加权，其余各级权重相同。求平均而不是求和，所以中间值不超过图像里最亮的值。
3. 最后一遍乘以颜色和强度，加到图像上。一共 `2n` 个通道，第一级以后都在缩小的尺寸上。

中间结果用 `RGBA16_FLOAT`；设备不能对它渲染或线性过滤时用 `RGBA8_UNORM`，目标存线性值时用 `RGBA8_UNORM_SRGB`。

**图层的范围**像投影一样自动增大，增大的量按每一级的高斯尾部算到看不见为止（8 位的半级），强度越高越大。这样光不会在一个方框的边上断掉。它有硬上限：第 `k` 级到 `6 (2^k - 1)` 像素为止恰好是 0，所以任何强度都不超过 762 像素。实际用到的部分还受画布可见范围和 `max_texture_2d` 限制，装不下时保留可见的部分（与模糊相同）。

**移动**：金字塔的格子从图层变换的原点开始，图层移动整数个像素时光完全不变。内容在图层里移动一个像素时有小的变化，实测见交接文件，测试按它设了上限。

### 3.5 帧反馈（#41）、网格扭曲（#54）与粘液融合（#65）

- **帧反馈**：以 `feedback_key` 标识跨帧持久离屏纹理（每帧上限 4 个、总显存上限 32 MiB，超限返回 `LNV_ERR_LIMIT_EXCEEDED`），将上一帧结果乘以 `feedback_decay` 与本帧合成，用于频谱拖尾与光迹。设备丢失或尺寸变更时清空重建。
- **网格扭曲**：`LnvMeshWarpDesc` 支持最大 `32×32` 控制点双三次/双线性网格（四角定位 corner pin、膨胀、球面化、液化）；提供**翻页卷曲**（page curl）参数化预设。
- **粘液融合（metaball）**：组合模糊 + `alpha_threshold`（§3.2）或 SDF smooth-min，提供共用预设（同时供 OQ-2 的多玻璃融合复用）。

### 3.6 内置效果库与光效预设（#32, #42）

全部内置效果通过 §3.2 `LNV_FILTER_CUSTOM`（框架自带 `shaderc` 预编译着色器）实现，各自提供参数结构体、文档与 Golden：

- **内置画面效果（#42，Rev 2 扩展）**：暗角（vignette）、色差（chromatic aberration）、像素化（pixelate）、胶片颗粒（film grain）、波浪（wave）、水面涟漪（ripple）、雾（fog）、故障风（glitch）、CRT 扫描线（scanline）、LED 点阵（LED matrix）；低优追加：大半径非锐化掩模（复用模糊金字塔）、长投影/点光源放射投影、漩涡、极坐标、万花筒、六边形拼贴。
- **程序化图案与参数化形状（Rev 2）**：棋盘格（透明背景预览，编辑器通用）、细胞噪声（Voronoi）；参数化形状构造器（星形、正多边形、扇形、弧，对照 `QtQuick.Shapes.DesignHelpers`）。
- **常用光效预设（#32）**：流光边框（旋转圆锥渐变 + 外发光）、光标聚光（卡片表面/边框随指针高光）、霓虹文字/线条（描边 + 辉光）、新拟态（亮暗双外阴影 + 内阴影）、发光粒子（§6.2 + 加色 + 辉光）、呼吸/脉冲光（发光强度周期动画，遵守 WCAG 2.2.2 与“减少动画”）。
- **放 1.x**：保边模糊、分通道模糊、矢量场模糊、直方图类自动调色（GLES3 无计算着色器，需多遍归约）。

### 3.7 UI 子树离屏纹理源（Opus 工作包 E）

为需要把任意 UI 子树（如播放器封面、歌词卡片、动态缩略图或自定义 shader 输入）捕捉为可采样纹理的效果提供统一原语（类似 `ShaderEffectSource` / `Layer.enabled`），与 §4.2 共享离屏纹理池与设备丢失重建生命周期：

```c
typedef uint32_t LnvSubtreeTextureRefresh;
#define LNV_SUBTREE_TEX_LIVE   0u   /* re-render whenever the source subtree is dirty */
#define LNV_SUBTREE_TEX_MANUAL 1u   /* render once and only refresh on explicit invalidate */

typedef struct LnvSubtreeTextureDesc {
    uint32_t size;                        /* = sizeof(LnvSubtreeTextureDesc) */
    uint32_t width_px;                    /* 0 = follow source layout size * scale */
    uint32_t height_px;                   /* clamped to [1, caps.max_texture_2d] within total VRAM budget */
    bool     generate_mipmaps;            /* generate full mip chain for minification/blur */
    bool     trilinear_filter;            /* sample with mip_filter = LINEAR (needs mipmaps) */
    bool     hide_source;                 /* suppress drawing source in its original slot */
    LnvSubtreeTextureRefresh refresh_mode;/* LIVE or MANUAL */
    uint32_t flags;                       /* reserved, must be 0 */
} LnvSubtreeTextureDesc;

/** Initialize LnvSubtreeTextureDesc with safe defaults. @thread any @ownership Pure value. */
LNV_INLINE LnvSubtreeTextureDesc lnv_subtree_texture_desc_default(void);
```

关键契约：
- **像素尺寸与显存上限**：`width_px`/`height_px` 为物理像素尺寸；单边上限跟随设备 **`caps.max_texture_2d`**（不写死 4096，以适配 8K 与高 DPI 屏幕），同时受总显存预算限制（默认 `64 MiB`，可配置）；超出任一限制返回 `LNV_ERR_LIMIT_EXCEEDED`。零尺寸且布局未定案时跳过本帧渲染并保持上一有效帧或透明纹理。
- **Mipmap 与三线性采样**：当前 `src/render2d/render2d.c:1095-1102` 的 `smp_linear` 硬编码 `mip_filter = LNV_GPU_FILTER_NEAREST`；本节引入独立的 `smp_trilinear`（`min/mag/mip_filter = LNV_GPU_FILTER_LINEAR`）并在渲染完子树后生成完整 mipmap 链（GPU blit/降采样管线，GLES3 走 `glGenerateMipmap` 或降采样通道；不支持 mipmap 渲染时自动回退至 1 级并记 `LNV_LOG_WARN`）。
- **刷新模式**：`LIVE` 在源子树或缩放系数标脏时自动重绘；`MANUAL` 仅在首次创建或应用调用 `lnv_ui_subtree_texture_invalidate` 时重绘，静止期零 GPU 开销。
- **隐藏源节点（`hide_source`）**：源子树照常参与布局与（可选）输入/语义策略声明（默认不因隐藏源丢失布局占位），但不向主画布输出像素，仅写入目标纹理供特效层/自定义着色器引用。
- **暴露纹理句柄与生命周期**：向自定义着色器（`LNV_FILTER_CUSTOM` / `lnv_canvas_draw_custom`）与 `lnv_canvas_draw_image` 暴露借用的 `LnvRender2DImage` / `LnvGpuTexture` 句柄；该句柄仅在本次销毁、尺寸变更或设备丢失重建前有效（应用不得跨重建缓存裸句柄）。
- **防环与重入**：禁止源子树直接或间接引用自身产出的纹理（检测到环路立即跳过采样并记 `LNV_LOG_ERROR`）；所有离屏目标归 `LnvRender2D` 池管理，设备丢失后首帧自动重建并触发一次重绘。

### 3.8 不互相等的通道合着画（`T6-REF-02`，2026-12-31 实现）

一屏 24 张带阴影的卡片，每张是一个图层加四步滤镜：以前是 120 个渲染通道，手机上每个 0.1 到 0.16 毫秒的处理器时间。现在同一步的 24 份排进一张纹理的不同格子，一个通道画完。公共接口没有变，只多了 `LnvRender2DStats::render_passes`。

**哪些合**（`src/render2d/pass_plan.c`，和显卡无关）：

1. 什么都不读的通道在第 1 层，其余的比它读到的最高的那个多一层。同一层里的通道互相不需要，所以和它们是不是同一种滤镜没有关系；录制的先后不变，画出来的也不变。
2. 同一层里，像素格式和清除的颜色一样的进同一张纹理。格子之间空一个像素，免得线性取样取到邻居。纹理的宽高是 2 的幂：那样每个像素的中心都是能准确写出来的数，否则有的显卡取样时会带进旁边像素的 1/256。
3. 合着画时纹理活得更久：所有图层要留到最后一步阴影。这样多占的超过四分之一（少于 4 MiB 不算）时，把画布按先后切成几段，后一段用前一段的纹理；切到 16 段还超，就各画各的。
4. 三种必须自己有一张纹理：应用自己的滤镜读的、混合模式读的、按透视画的图层。它们的着色器在哪里取样，框架不知道，或者会取到格子以外。

**怎么放**（`src/render2d/passes.c`）：录制时通道只有大小和号码，坐标按“自己一张”记；画布结束时排好，再改读它们的那几样东西的坐标。自己一张的什么都不改，所以只有一个滤镜的画布和以前逐字节一样。

**纹理从哪来**：从池里取，上一帧用过的这一帧马上再用，不等显卡画完。只有一条队列，命令按次序执行，处理器从不碰这些纹理，每个画布先写后读，屏障等前面所有的写和读；D3D11、Metal 和 OpenGL 由系统照这个次序管。只有销毁要等。

**纹理建不出来**时，先退回各画各的（每张都小）；仍然建不出来的那几个通道不画，读它们的东西也不画，别的照画。记一条错误（同一种每 600 帧一条），`LnvRender2DStats::dropped_commands` 加上少画的个数，`lnv_render2d_end` 仍然成功。设备丢失还是整帧失败。

**对错**：`render2d.<后端>.passes_together` 用随机的画布（图层套图层、19 种滤镜、玻璃、裁剪、混合、透视）把两种画法比一遍。中间一步差 1/255 是允许的；后面的步骤可能把它放大，所以限的是差超过 1 级的分量总数。`passes_cards` 守着通道数和字节。量到的数在 `docs/decisions/2026-12-31-passes-together.md`。

---

## 4. 背景滤镜与液态玻璃材质（B, C, #2, #3）

### 4.1 背景滤镜：精确 C API（`T6-FX-05` 第 1 部分，2026-12-22 审定）

```c
/** A filtered copy of what is behind a shape: frosted glass. @stability experimental */
typedef struct LnvCanvasBackdrop {
    uint32_t size;                   /* = sizeof(LnvCanvasBackdrop) */
    LnvRect rect;                    /* DIP in the current transform */
    LnvCornerRadii radii;            /* DIP */
    const LnvFilterOp *filters;      /* applied to the backdrop in order; copied */
    uint32_t filter_count;           /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
    float opacity;                   /* 0 = the backdrop as it was .. 1 = only the filtered one */
} LnvCanvasBackdrop;

LNV_INLINE LnvCanvasBackdrop lnv_canvas_backdrop_default(void);
LNV_API void lnv_canvas_draw_backdrop(LnvCanvas *canvas, const LnvCanvasBackdrop *backdrop);
```

典型用法：先画背后的内容，调用 `lnv_canvas_draw_backdrop`（模糊加提高饱和度），再在上面画半透明底色、边框和内容。

1. **一次绘制，不是 push/pop**（替换初稿的 `push_backdrop_rect` / `push_backdrop_path` / `pop_backdrop`）。它只负责“把这块地方换成过滤后的样子”，底色和内容由应用接着画，不需要成对调用。其他形状套在 `lnv_canvas_push_clip_path` 里画。
2. **替换，不是覆盖**：过滤后的背景取代原来的内容。画布或所在图层是半透明的时候，普通叠加会让清晰的原图从模糊图下面透出来，所以先擦除、再相加。只能替换它所在的那个图层里的内容：玻璃画在普通分组图层里时，图层下面的内容仍然在。画布不透明时看不出区别；画布半透明（透明窗口）时，根上清晰的原图会从玻璃下面透出来。两层都需要蒙版的裁剪（路径、圆角、转过的矩形）会产生内部图层，情况相同。滤镜链里有投影、描边、渐隐或会改变透明度的矩阵时，说明应用想要半透明的结果，这时叠加在原图上。颜色表（包括曲线）按不改变透明度处理：表里有没有改透明度，录制时不知道，而绝大多数表只改颜色。改变透明度的表，在不透明的画布上会让原图透出来，在半透明的画布和图层里会留下半透明的洞；要让背景变透明，用颜色矩阵。
3. **边缘**：模糊默认取矩形外真实的内容，到画布或根图层的边缘后重复最后一排像素。模糊的 `tile_mode` 设成 `CLAMP`、`MIRROR` 或 `REPEAT` 时只用矩形内的内容，旁边有明亮的东西经过也不会透进来。
4. **能看到什么**（W3C Filter Effects Level 2 的 Backdrop Root）：画布上目前为止画过的一切，包括先画的背景滤镜（上层能看到下层）。最近的、`opacity < 1`、有滤镜或混合模式不是 `NORMAL` 的外层图层是界限：只能看到这个图层自己的内容，否则透明度会被算两次。只用来分组的图层，以及嵌套裁剪产生的内部图层，会被看穿。
   - 分组图层里的条目用 `ADD`、`SCREEN`、`MULTIPLY` 时，只与这个图层自己的内容混合，玻璃看到的也是这样混合之后的结果。
   - 嵌套裁剪压栈时混合模式不是 `NORMAL`，产生的内部图层就是界限，玻璃什么也看不到。
   - 与 W3C 的差别：矩形、圆角和路径裁剪不构成界限，它们只限制玻璃显示在哪里，不限制玻璃看到什么。嵌套路径裁剪时，外层裁剪也只作用于结果。
5. `lnv_canvas_push_opacity` 与 `opacity` 相乘；`lnv_canvas_push_blend` 不起作用。
6. 目标用 `LNV_GPU_LOAD_LOAD` 打开时，画布之前就有的内容不属于背景。要让玻璃盖在视频或 3D 上，把它们作为画布的第一张图画进来（`lnv_canvas_draw_yuv`、`lnv_canvas_draw_texture`）。
7. `LNV_RENDER2D_FILTERS=OFF` 时记录 `LNV_ERR_UNSUPPORTED`，不会静默画错。

### 4.2 实现：重放，不拷贝

初稿要求切分渲染通道、再拷贝外接矩形。这在交换链上做不到：各后端的交换链图像只能当渲染目标，不能采样，也不能当拷贝源（D3D11/12 `RENDER_TARGET_OUTPUT`、Vulkan `COLOR_ATTACHMENT`、Metal `framebufferOnly`）。全部改成先画到中间纹理，会让不用玻璃的帧也多一次整屏拷贝；移动 GPU 上切分主通道还要整屏写回再读入。因此改为：

1. **重放**：记录到 `lnv_canvas_draw_backdrop` 时，新建一个只有玻璃大小（加上滤镜需要的外扩）的离屏通道，用同一批实例数据把当前通道和各层祖先通道里已经记录的条目再画一遍，跑滤镜链，结果作为一个条目画回去。主通道不切分，不使用本功能的帧 GPU 命令不变。
2. **通道执行顺序**改为“录制完成的先后”：图层在 `pop` 时完成，裁剪蒙版在压栈时完成，滤镜和重放在创建时完成，主通道最后。每个通道只读取更早完成的通道，所以天然是正确的顺序（2026-12-31 起在这个顺序上再分层，见 §3.8）。原来“深度优先”的规则（`RFC-0007`）在重放里不成立：玻璃所在图层的兄弟图层必须先画完。
3. **范围自下而上传递**：重放和每一步滤镜只算最终看得见的部分所需要的像素，小面板不会让整屏参与模糊。
4. **纹理池**：中间纹理按尺寸分桶复用，面板连续改变大小时显存不增长（有测试）；每块玻璃的结果要留到帧末；设备丢失后随其他内部资源一起重建。
5. **不设每帧数量上限**：初稿的上限 8 会让第 9 块玻璃悄悄变成纯色。代价如实写在头文件里：每块玻璃要重画它背后的内容，再加几个滤镜通道。`LnvRender2DStats::filter_passes` 可以看到步数，合着画以后真正开了几个通道看 `render_passes`（§3.8）。
6. **只重画盖得到的条目**：重放前用条目的外接矩形判断，范围外的不提交给 GPU。
7. **分组图层里有混合模式时**，这一层先单独重放到自己的透明纹理，再叠到更下面的内容上，多一个通道；没有混合模式时直接画在一起。
8. **透明度不超过 1**：浮点画布上 `ADD` 会让 alpha 大于 1，滤镜和玻璃都按 1 处理。
9. **以后再做**：背后内容不变时复用上一帧的结果；相邻玻璃共享一次重放。先有实测瓶颈再加。

### 4.3 液态玻璃：精确 C API（决策 C，`T6-FX-05` 第 2 部分，2026-12-22 审定）

```c
/** One piece of lnv_canvas_draw_glass. Array element, so without a `size`. @stability experimental */
typedef struct LnvGlassShape {
    LnvRect rect;                    /* DIP in the current transform */
    LnvCornerRadii radii;            /* DIP; at least `bevel` of the glass, or the rim gets mitred corners */
} LnvGlassShape;

#define LNV_CANVAS_MAX_GLASS_SHAPES 8u

/** Thick glass that bends what is behind it: liquid glass (RFC-0029 §4.3). @stability experimental */
typedef struct LnvCanvasGlass {
    uint32_t size;                   /* = sizeof(LnvCanvasGlass) */
    uint32_t shape_count;            /* 1..LNV_CANVAS_MAX_GLASS_SHAPES */
    const LnvGlassShape *shapes;     /* one piece of glass together; copied */
    const LnvFilterOp *filters;      /* applied to the backdrop before it is bent, usually a small blur; copied */
    uint32_t filter_count;           /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
    float merge;                     /* DIP: shapes closer than this flow into each other; 0 = they only overlap */
    float bevel;                     /* DIP: width of the curved rim, at most half of a shape's shorter side */
    float depth;                     /* DIP: from the rim down to the backdrop; more bends further */
    float refraction;                /* refractive index, 1..3: 1 = no bending, 1.5 = window glass */
    float dispersion;                /* 0..1: how much red and blue are bent apart; above 0.25 looks cheap */
    LnvVec2 light;                   /* towards the light in the current transform, any length; (0, 0) = none */
    LnvColor8 tint;                  /* laid over the backdrop */
    LnvColor8 highlight;             /* light along the rim */
    LnvColor8 shadow;                /* beside the glass, never under it */
    float shadow_sigma;              /* DIP */
    LnvVec2 shadow_offset;           /* DIP */
    float opacity;                   /* 0 = nothing .. 1 */
} LnvCanvasGlass;

LNV_INLINE LnvCanvasGlass lnv_canvas_glass_default(void);
LNV_API void lnv_canvas_draw_glass(LnvCanvas *canvas, const LnvCanvasGlass *glass);
```

默认值：斜面 12 DIP、深度 14 DIP、折射率 1.5、色散 0.1、光从左上方来、白色着色 10%、高光 70%、投影 σ 8 DIP 下移 4 DIP（`OQ-2` 的初值，等负责人看过真实界面后微调）。

1. **背景从哪来**：与 §4.1、§4.2 完全相同（重放、Backdrop Root、替换语义、半透明画布、`LOAD` 目标的限制）。
2. **不采样别的玻璃**：同一次调用里的形状算一整块玻璃，互相看不见。分开的调用按先后叠加，后面的能看到前面的；应当连成一体的控件放进同一次调用。
3. **光学模型**：玻璃中间是平的，边缘 `bevel` 宽的一圈沿超椭圆 `h = (1 - u⁴)^¼` 弯下去（`u` 从内侧的 0 到外缘的 1）。视线垂直向下，在曲面上按斯涅尔定律偏折，再走过 `depth + bevel·h` 的距离落到背景上。平的部分没有偏移，也不多采样。
4. **色散**：红、蓝的偏移量分别乘 `1 ∓ dispersion`，只在边缘多采样两次；设为 0 就没有。
5. **融合**：对有符号距离做三次平滑最小值，作用距离是 `3·merge`，两个形状的间距正好等于 `merge` 时连上。作用强度再乘 `(1 - n₁·n₂)/2`（两条边的法线夹角）：并排的胶囊，上下边缘朝向相同，不参与融合，所以不会鼓包；相对的两条边完全参与。常见的摆法，轮廓超出外接矩形不到 `0.2·merge`；圆角很小、错开重叠的摆法可到 `0.26·merge`，留边按 `0.3·merge` 算。`merge` 明显大于圆角半径时，融合处的轮廓会有折角（实测最大 23°），所以 `merge` 不要超过圆角半径。三个以上形状同时靠在一起时，结果与数组顺序略有关系。
6. **光**：沿轮廓一条约 1 DIP 宽的亮线，朝光的一侧最亮，背光侧约 70%，侧面约 25%；曲面上再有一层淡的反光，加上它以后背光侧约 88%。光的方向随当前变换一起转。跟随陀螺仪或触点移动由应用每帧改 `light`；减少动画时保持不动。
7. **投影**只画在玻璃旁边，不会让玻璃本身变暗。
8. **圆角半径至少取 `bevel`**：更小时，斜面在角上是斜接的，会看到一条折线。§2 的连续曲率圆角接入时，在 `LnvCanvasGlass` 末尾加一个整块玻璃共用的 `const LnvCornerShape *`，折射和投影随轮廓一起更新；`LnvGlassShape` 是数组元素，不再加字段。
9. `LNV_RENDER2D_FILTERS=OFF` 时记录 `LNV_ERR_UNSUPPORTED`。静态链接时，不调用本函数的程序不会带上它的着色器。

与初稿的差别：去掉 `curvature`（曲面固定）、`allow_foldover`（真实折射自然会在强弯曲处翻转，减小 `depth` 即可避免）、`preblur_sigma_px`（改用通用的 `filters`）、`fallback_opaque_color`（减少透明效果时，应用或主题直接填充不透明颜色，不需要玻璃参数）、`quality_flags`（低端设备把 `dispersion` 设为 0、少用模糊）、决策 C 的 `splay`。

**留到后面**：

- **自适应着色**（已做：`lnv_effect_legible`，`RFC-0054`，做法不同）：在背景的最小一级上取平均亮度，按 WCAG 4.5:1 调整着色；达不到时抬高着色不透明度（默认上限 `0.78`，主题令牌）。
- **Clear / Tinted 两种预设**、短边 `< 110 dp` 的小控件按比例缩小斜面、浅深色翻转：由主题提供（`T6-FX-10`），底层参数已经够用。
- **背景放大镜**（取色器、文本选择；已做：`lnv_effect_magnify`，`RFC-0054`）：需要中间也放大，与本函数的平顶不同，单独设计。
- **使用指引**：只用于浮动导航层（工具栏、标签栏、弹窗、Toast、侧边栏），不用于滚动列表的每一行，也不要一层层叠很多块。

**静态背景复用：不做**（架构师，2026-12-29）。原来的想法是背后没变时不再重画、重新模糊，直接用上一帧的结果。量过（RTX 4070 Laptop，D3D11，Release，1920 × 1080 的页面）：一条 800 宽的工具条每帧 0.03 毫秒显卡时间，20 块 240 × 160 的一共 0.31 毫秒，144 Hz 的一帧是 6.9 毫秒，省不出东西；代价却是一套失效规则，要知道背后每一个条目、图片、滤镜参数有没有变，漏一处就是画面不更新。窗口完全不变时本来就不重画。手机的显卡慢得多，等有真机时再量；那时若值得，另写一节。

---

## 5. 混合模式、合成运算、描边、渐变与文字效果

### 5.0 `T6-FX-06` 总则（2026-12-27 审定）

§5.1–5.4 是精确 C API，全部新符号标 `@stability experimental`，在 `render2d.h`；`LnvPaint`、`LnvStroke`、`LnvCanvasLayer` 的布局不变。

**共同的规则**

1. **按需付体积**：每一类功能的代码和着色器各在自己的 `.c` 里，只有公共函数引用它们。画布、批处理和图层弹栈里只留通过指针调用的接口。没有调用这些函数的程序，代码加着色器最多增加 1 KB。
2. **输入**：非有限的数、负的宽度、未知的种类和标志、`size` 太小，记录 `LNV_ERR_INVALID_ARGUMENT`；超过上限记录 `LNV_ERR_LIMIT_EXCEEDED`；空的形状、宽度为 0 的描边、不可逆的变换什么都不画，不算错误（动画会经过 0）。错误留在画布上，`lnv_render2d_end` 返回它，和其他绘图函数一样；下一帧可以接着用。
3. **坐标**是当前变换里的 DIP。整数倍以外的缩放下，矩形类按已有函数的规则对齐像素；转过或斜切的不对齐。
4. **设备丢失**后，着色器、管线和缓存的几何随 Render2D 的其他资源重建。
5. 从右到左不镜像这一层：虚线的方向、四边的左右都是几何上的。

**次序**：描边、填充、混合、渐隐的 Render2D 部分、四边边框，在第一个 PR 里。控件的 `edgeFade` 属性和 `lnv_scroll_area_push_view` 在随后的 `T6-FX-06` UI PR 里完成。

**不做**：端点装饰（箭头、圆点）和极光、噪点预设留给应用；控件的四边边框属性、`KHR_blend_operation_advanced` 和 framebuffer fetch 快路径放到 1.0 之后。快路径只会改变速度：各后端的结果以重放加着色器为准。

**性能**（`bench-render2d-styles`，Release，1920×1080，RTX 4070 Laptop、Win11；120 帧取中位数，跑三遍取最小值；2026-12-27）

GPU 时间，毫秒：

| 场景 | D3D11 | D3D12 | Vulkan | 与什么比 | D3D11 | D3D12 | Vulkan |
| :--- | ---: | ---: | ---: | :--- | ---: | ---: | ---: |
| 1000 条虚线，样式相同 | 0.32 | 0.27 | 0.27 | 1000 条实线 | 0.04 | 0.06 | 0.05 |
| 同上，偏移每帧在变 | 0.32 | 0.27 | 0.27 | 同上 | 0.04 | 0.06 | 0.05 |
| 6000 段的路径，蚂蚁线 | 0.09 | 0.08 | 0.08 | 同一条实线 | 0.06 | 0.06 | 0.06 |
| 200 个圆角矩形，蚂蚁线 | 0.27 | 0.25 | 0.23 | 实线 | 0.05 | 0.05 | 0.05 |
| 几乎整屏的选框，蚂蚁线 | 0.03 | 0.02 | 0.02 | 实线 | 0.06 | 0.05 | 0.06 |
| 整屏图案 | 0.09 | 0.17 | 0.11 | 整屏画一张图 | 0.05 | 0.07 | 0.06 |
| 整屏线性渐变，抖动 | 0.06 | 0.06 | 0.06 | 已有的渐变 | 0.05 | 0.06 | 0.06 |
| 整屏网格渐变 8×8 | 0.22 | 0.20 | 0.17 | 整屏纯色 | 0.04 | 0.05 | 0.06 |
| 整屏图层，`OVERLAY` | 0.14 | 0.16 | 0.16 | 整屏普通图层 | 0.12 | 0.15 | 0.14 |
| 整屏图层，`XOR` | 0.17 | 0.18 | 0.17 | 同上 | 0.12 | 0.15 | 0.14 |
| 200 个四边边框 | 0.08 | 0.08 | 0.06 | 描边的圆角矩形 | 0.04 | 0.05 | 0.05 |
| 整屏内容，上下渐隐 | 0.09 | 0.11 | 0.10 | 只裁剪 | 0.04 | 0.04 | 0.04 |

- 1000 条虚线录制加提交的 CPU 时间是 0.34–0.36 ms，同样方法画的实线 0.29–0.32 ms；都是一次绘制、1000 个实例。虚线在 GPU 上贵：每个像素都要看相邻三个周期里的虚线。
- 蚂蚁线的 6000 段路径每帧上传 33 KB（样式表），不展平、不上传几何；已有的 `lnv_canvas_stroke_path` 每帧上传 13.8 MB，CPU 5.7–9.3 ms。
- 稳态每帧没有堆分配。用到新样式的每个目标每帧多上传 32 KB。
- 原来的预算是：虚线的 CPU 时间不超过实线的 2 倍，图案不超过画图的 2 倍，混合图层不超过普通图层的 3 倍。只有 D3D12 上的图案超出，是 2.4 倍，整屏多 0.10 ms：图案要自己取四次像素，采样器不知道图像在图集里的边界。

手机（Adreno 750，Android 16，Vulkan，1920×1080，60 帧取中位数，跑一遍），GPU 时间，毫秒：

| 场景 | 新画法 | 与什么比 | |
| :--- | ---: | :--- | ---: |
| 1000 条虚线 | 10.7 | 1000 条实线 | 0.9 |
| 200 个圆角矩形，蚂蚁线 | 13.3 | 实线 | 3.1 |
| 几乎整屏的选框，蚂蚁线 | 0.9 | 实线 | 2.7 |
| 6000 段的路径，蚂蚁线 | 3.7 | 同一条实线 | 2.7 |
| 整屏图案 | 3.1 | 整屏画一张图 | 1.2 |
| 整屏线性渐变，抖动 | 3.4 | 已有的渐变 | 2.3 |
| 整屏网格渐变 8×8 | 6.2 | 整屏纯色 | 0.6 |
| 整屏图层，`OVERLAY` | 3.7 | 整屏普通图层 | 3.1 |
| 200 个四边边框 | 1.7 | 描边的圆角矩形 | 3.0 |
| 整屏内容，上下渐隐 | 2.7 | 只裁剪 | 0.9 |

手机上一帧里上千条长虚线（密集的网格线）已经超过 60 Hz 预算的一半；按比例算，一百条约 1 毫秒。没有测平板和 macOS。

**测试**

- 参考算法独立编写，逐像素比较：虚线、修剪对照 `lnv_path_stroke_to_outline` 展开的轮廓做超采样；混合对照 W3C 与 PDF 的公式，颜色和透明度各一组；图案、渐变、网格、边框、渐隐各有一个 CPU 参考。
- 极端输入：一条线上一亿段虚线、周期接近 0、坐标很大、变换退化、每次分配失败一遍。
- 随机画布程序（描边、填充、混合、图层、裁剪组合）在 ASan、UBSan、D3D 与 Vulkan 验证层下没有报告。
- 修剪从 0 到 1 的最后一帧与不修剪的逐像素相同；`trim_offset`、`dash_offset` 加上几万个整圈，画面不变。
- 没有调用这些函数的帧，GPU 命令和改动前相同（OQ-1）；链接检查确认没有用到的着色器不在程序里。

### 5.1 完整混合模式：精确 C API（#11, #39，2026-12-27 审定）

```c
/* More values of LnvCanvasBlend, for lnv_canvas_push_blend_layer only. Cb, Cs: the colours of what is behind and of the layer,
 * unpremultiplied, 0..1. */
#define LNV_CANVAS_BLEND_OVERLAY 4u
#define LNV_CANVAS_BLEND_DARKEN 5u
#define LNV_CANVAS_BLEND_LIGHTEN 6u
#define LNV_CANVAS_BLEND_COLOR_DODGE 7u
#define LNV_CANVAS_BLEND_COLOR_BURN 8u
#define LNV_CANVAS_BLEND_HARD_LIGHT 9u
#define LNV_CANVAS_BLEND_SOFT_LIGHT 10u
#define LNV_CANVAS_BLEND_DIFFERENCE 11u
#define LNV_CANVAS_BLEND_EXCLUSION 12u
#define LNV_CANVAS_BLEND_HUE 13u
#define LNV_CANVAS_BLEND_SATURATION 14u
#define LNV_CANVAS_BLEND_COLOR 15u
#define LNV_CANVAS_BLEND_LUMINOSITY 16u
#define LNV_CANVAS_BLEND_SUBTRACT 17u      /* max(Cb - Cs, 0) */
#define LNV_CANVAS_BLEND_DIVIDE 18u        /* min(Cb / Cs, 1); 0 / 0 = 0 */
#define LNV_CANVAS_BLEND_LINEAR_BURN 19u   /* max(Cb + Cs - 1, 0) */
#define LNV_CANVAS_BLEND_LINEAR_LIGHT 20u  /* Cb + 2 Cs - 1, clamped */
#define LNV_CANVAS_BLEND_VIVID_LIGHT 21u   /* Cs <= 0.5: burn with 2 Cs, else dodge with 2 Cs - 1 */
#define LNV_CANVAS_BLEND_PIN_LIGHT 22u     /* Cs <= 0.5: min(Cb, 2 Cs), else max(Cb, 2 Cs - 1) */
#define LNV_CANVAS_BLEND_HARD_MIX 23u      /* Cb + Cs >= 1 ? 1 : 0 */
#define LNV_CANVAS_BLEND_DARKER_COLOR 24u  /* the whole colour with the smaller luminosity; equal: Cb */
#define LNV_CANVAS_BLEND_LIGHTER_COLOR 25u
/* Porter-Duff: with NORMAL (SRC_OVER) and ADD (PLUS) the twelve operators. */
#define LNV_CANVAS_BLEND_SRC 26u
#define LNV_CANVAS_BLEND_DST 27u           /* the layer is not seen */
#define LNV_CANVAS_BLEND_DST_OVER 28u
#define LNV_CANVAS_BLEND_SRC_IN 29u
#define LNV_CANVAS_BLEND_DST_IN 30u        /* the layer is a mask for what is behind it */
#define LNV_CANVAS_BLEND_SRC_OUT 31u
#define LNV_CANVAS_BLEND_DST_OUT 32u       /* the layer is an eraser */
#define LNV_CANVAS_BLEND_SRC_ATOP 33u
#define LNV_CANVAS_BLEND_DST_ATOP 34u
#define LNV_CANVAS_BLEND_XOR 35u
#define LNV_CANVAS_BLEND_SRC_OVER LNV_CANVAS_BLEND_NORMAL
#define LNV_CANVAS_BLEND_PLUS LNV_CANVAS_BLEND_ADD

/**
 * lnv_canvas_push_layer with every LnvCanvasBlend in `layer->blend`. What is behind the layer is drawn a second time, where the
 * layer is, for all modes but NORMAL, ADD, SCREEN, SRC, DST, DST_IN and DST_OUT.
 * Built without layer filters (LNV_RENDER2D_FILTERS=OFF): LNV_ERR_UNSUPPORTED for all but the first four.
 * @return void (errors recorded on canvas).
 * @ownership Copies `layer` and its filters.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_push_blend_layer(LnvCanvas *canvas, const LnvCanvasLayer *layer);
```

1. **单独的函数**：`lnv_canvas_push_layer`、`lnv_canvas_push_blend` 仍然只接受前四种，遇到新的值记录 `LNV_ERR_INVALID_ARGUMENT`，错误文字写出该用哪个函数。它们若接受全部模式，每个用图层的程序都会带上混合的着色器。
2. **公式**：4–25 用 W3C Compositing and Blending Level 1 的 `Cs' = (1 - αb)·Cs + αb·B(Cb, Cs)`，再按普通叠加合成；未列在 W3C 里的九种用上面注释里的 `B`。`DARKER_COLOR`、`LIGHTER_COLOR` 的亮度是 `0.3 R + 0.59 G + 0.11 B`，与 W3C 的 `Lum` 相同。26–35 是 `co = Fa·αs·Cs + Fb·αb·Cb`。
3. `MULTIPLY` 在这个函数里按公式算，背后半透明时也正确；`lnv_canvas_push_layer` 的 `MULTIPLY` 只在不透明的背景上准确，不变。
4. **数值空间**：按目标存储的数值混合，和已有的模式一致：UNORM 目标是 sRGB 编码值，`_SRGB` 与浮点目标是线性光。4–25 把未预乘的颜色截断到 0..1，浮点目标上的高亮在这些模式里不保留。`HARD_MIX` 的比较留半个 1/255 的余量；`DIVIDE` 的 0/0、`HUE` 与 `SATURATION` 的灰色、`DARKER_COLOR` 与 `LIGHTER_COLOR` 的相等，都把小于 0.0002 的差别当作没有（8 位 sRGB 目标最小的一级是 0.0003）。这些公式在那里跳变，不留余量各后端就不一致。图层和背后的像素用最近点采样取：双线性采样在像素中心也会混进一点相邻像素（Adreno 上 1/256），同样会被放大。
5. **作用范围**是 `bounds` 与裁剪的交集。`SRC`、`SRC_IN`、`SRC_OUT`、`DST_IN`、`DST_ATOP` 在图层透明的地方也会清掉背后的内容，出了这个范围就不动。裁剪边缘的半透明像素按覆盖率在“混合后”和“原样”之间过渡。
6. `opacity` 先乘到图层上，再混合；滤镜在它前面。
7. **能看到什么**：4–25 与背景滤镜相同（§4.1 第 4 条），普通分组图层会被看穿。26–35 只涉及所在图层自己的内容，因为只有那里能擦除；嵌套裁剪产生的内部图层也算一层（`KI-042`）。做蒙版时把内容和蒙版放进同一个图层。
8. 目标用 `LNV_GPU_LOAD_LOAD` 打开时，之前就有的内容看不到，按透明处理；`SRC`、`DST_IN`、`DST_OUT` 不受影响。
9. 清除类的模式（`SRC`、`SRC_IN`、`SRC_OUT`、`DST_IN`、`DST_ATOP`）在图层里什么都没画、或不透明度为 0 时照样清除。

**实现**：`lnv_canvas_push_blend_layer` 压入一个普通图层，在栈条目里记下弹栈时合成用的函数指针；`lnv_canvas_pop` 只通过这个指针用到 `blend.c`，所以不用它的程序不含混合的代码和着色器。弹栈时用 §4.2 的重放取得背后的像素，一个着色器（`render2d_blend.hlsl`）按模式编号计算。4–25 直接输出 `Cs'`，用普通叠加画一次。26–35 先擦掉 `c·(1 - Fb)`，再加上 `c·Fa·αs·Cs`，`c` 是覆盖率；`Fa` 与背景无关的不重放。

### 5.2 描边与四边边框：精确 C API（#12, #58，2026-12-27 审定）

```c
/* ---- Shapes: what lnv_canvas_stroke_shape and lnv_canvas_fill_shape draw ---- */
typedef uint32_t LnvCanvasShapeKind;
#define LNV_CANVAS_SHAPE_RECT 0u
#define LNV_CANVAS_SHAPE_ROUNDED_RECT 1u
#define LNV_CANVAS_SHAPE_ELLIPSE 2u
#define LNV_CANVAS_SHAPE_ARC 3u            /* stroke only */
#define LNV_CANVAS_SHAPE_LINE 4u           /* stroke only */
#define LNV_CANVAS_SHAPE_POLYLINE 5u       /* stroke only */
#define LNV_CANVAS_SHAPE_PATH 6u

typedef struct LnvCanvasShape {
    uint32_t size;                   /* = sizeof(LnvCanvasShape) */
    LnvCanvasShapeKind kind;
    LnvRect rect;                    /* RECT, ROUNDED_RECT; ELLIPSE: its bounds */
    LnvCornerRadii radii;            /* ROUNDED_RECT */
    LnvVec2 p0, p1;                  /* LINE: from, to; ARC: p0 = center */
    float radius;                    /* ARC */
    float start_angle, sweep_angle;  /* ARC, as in lnv_canvas_stroke_arc */
    const LnvVec2 *points;           /* POLYLINE; borrowed for the call */
    uint32_t point_count;            /* 0..LNV_CANVAS_MAX_POLYLINE_POINTS */
    bool closed;                     /* POLYLINE: joined from the last point to the first */
    const LnvPathData *path;         /* PATH; borrowed for the call */
    LnvFillRule fill_rule;           /* PATH, when it is filled */
} LnvCanvasShape;

LNV_INLINE LnvCanvasShape lnv_canvas_shape_rect(LnvRect rect);
LNV_INLINE LnvCanvasShape lnv_canvas_shape_rounded_rect(LnvRect rect, LnvCornerRadii radii);
LNV_INLINE LnvCanvasShape lnv_canvas_shape_ellipse(LnvRect bounds);
LNV_INLINE LnvCanvasShape lnv_canvas_shape_arc(LnvVec2 center, float radius, float start_angle, float sweep_angle);
LNV_INLINE LnvCanvasShape lnv_canvas_shape_line(LnvVec2 from, LnvVec2 to);
LNV_INLINE LnvCanvasShape lnv_canvas_shape_polyline(const LnvVec2 *points, uint32_t count, bool closed);
LNV_INLINE LnvCanvasShape lnv_canvas_shape_path(const LnvPathData *path);   /* LNV_FILL_NONZERO */

/* ---- Strokes with dashes and trimming ---- */
#define LNV_CANVAS_MAX_DASHES 64u          /* = LNV_PATH_OPS_MAX_DASHES */
#define LNV_CANVAS_MAX_STROKE_SEGMENTS 65536u /* straight pieces of one dashed, trimmed or patterned path */

#define LNV_CANVAS_STROKE_FIT_DASHES 0x1u  /* closed shapes: scale the dashes a little, so that they come out even */

typedef struct LnvCanvasStroke {
    uint32_t size;                   /* = sizeof(LnvCanvasStroke) */
    uint32_t flags;                  /* LNV_CANVAS_STROKE_* */
    LnvStroke stroke;                /* width, align, cap, join, miter_limit. INSIDE and OUTSIDE: closed shapes that have a
                                      * rectangle only; LNV_ERR_UNSUPPORTED for the others */
    const float *dashes;             /* DIP, >= 0: on, off, on, ...; an odd count is used twice; all 0 = solid. Borrowed for the call */
    uint32_t dash_count;             /* 0..LNV_CANVAS_MAX_DASHES; 0 = solid */
    float dash_offset;               /* DIP: where in the pattern the shape begins; grows = the dashes move back */
    float trim_start, trim_end;      /* 0..1, clamped: the part of the length that is drawn; start >= end = nothing; 0 and 1 =
                                      * the same pixels as without trimming */
    float trim_offset;               /* moves that part along the shape; 1 = once around */
} LnvCanvasStroke;

LNV_INLINE LnvCanvasStroke lnv_canvas_stroke_default(float width);   /* centered, butt, miter, no dashes, trim 0..1 */

/**
 * Stroke a shape: dashed, trimmed, and with every LnvCanvasPaint. A solid stroke with a paint that LnvPaint has draws the same
 * pixels as lnv_canvas_stroke_*.
 * @return void (errors recorded on canvas).
 * @ownership Borrows its arguments for the call.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_stroke_shape(LnvCanvas *canvas, const LnvCanvasShape *shape, const LnvCanvasStroke *stroke,
                                     const LnvCanvasPaint *paint);

/* ---- A border with four different sides ---- */
typedef struct LnvCanvasBorder {
    uint32_t size;                   /* = sizeof(LnvCanvasBorder) */
    LnvRect rect;                    /* the outer edge */
    LnvCornerRadii radii;            /* of the outer edge; the inner ones are smaller by the widths, as in CSS */
    LnvInsets widths;                /* DIP, >= 0 */
    LnvColor8 left, top, right, bottom;
} LnvCanvasBorder;

LNV_INLINE LnvCanvasBorder lnv_canvas_border_default(LnvRect rect, LnvInsets widths, LnvColor8 color);

/** Two sides meet along the line from the outer to the inner corner. @return void (errors recorded on canvas).
 * @ownership Borrows `border` for the call. @thread owner thread @stability experimental */
LNV_API void lnv_canvas_draw_border(LnvCanvas *canvas, const LnvCanvasBorder *border);
```

1. **一个函数，形状作参数**，代替每种图元一个 `_ext`：否则描边七个、填充四个，共十一个新函数。
2. **虚线**的含义与 SVG、`path_ops.h` 相同，只有一处例外：闭合轮廓的起点前后都有线段时，两段接成一段，中间是接头；`path_ops.h` 在那里画两个端点。起点：矩形和圆角矩形在上边的左端（圆角矩形在左上圆角之后），椭圆在 +x 方向，都是顺时针；圆弧从 `start_angle` 沿 `sweep_angle`。路径的每个轮廓各自从头开始。
3. **蚂蚁线**：每帧改变 `dash_offset`。闭合形状加 `FIT_DASHES`，起点处就没有接缝：把虚线整体缩放，使周期数成为最接近的整数，至少一个。
4. **修剪**按整个形状的总长度计算，多个轮廓一个接一个画出来。`trim_offset` 取小数部分，超过终点的部分从起点接着画；闭合轮廓在那里是连着的，没有端点。虚线的位置从轮廓的起点算，不随修剪移动。剪出来的两端用 `cap`。起点 0、终点 1 时走不修剪的路径，不管 `trim_offset` 是多少，所以动画的最后一帧和不修剪的逐像素相同。`trim_offset` 和 `dash_offset` 先用双精度取余数再交给着色器，转了几万圈也不抖。
5. **对齐**与已有函数相同：矩形、圆角矩形、椭圆支持内、中、外。圆弧、直线、折线和路径只能居中：要求内、外时记录 `LNV_ERR_UNSUPPORTED`，错误文字指到 `lnv_path_stroke_to_outline`，它能先算出轮廓再填充。已有的 `lnv_canvas_stroke_*` 仍然忽略这种对齐，头文件的 `LnvStrokeAlign` 写明这一点。矩形的角总是尖的，和 `lnv_canvas_stroke_rect` 相同，`join` 不起作用。内、外对齐是把线移动半个宽度，长度按移动后的线计算，所以圆点是完整的。`INSIDE` 从不画到形状外面：线宽超过细长椭圆两端的曲率半径的两倍、或者超过整个椭圆时，移动后的线会翻过来，所以改为沿轮廓画两倍宽，再裁剪到椭圆里，这时虚线的长度沿轮廓计算。“画”的长度全是 0、端点又是 `BUTT` 时，什么都不画。
6. **密得看不清的虚线**：一个周期小于两个像素时逐渐变成均匀的平均浓度，不会闪烁，也不随段数变慢。
7. **精度**：直线、折线、矩形、圆角矩形、圆和圆弧上，每段虚线的位置和长度是精确的；边缘与现有图元一样按距离平滑，不按面积，所以斜边和圆头上单个像素的覆盖率与按面积算的最多差 0.22，两条边在同一个像素里相遇的地方（尖角、接头、圆头碰到另一条边）最多差 0.46（`style_stroke_*` 测试的上限）。曲线先展平，虚线在曲线上是近似的：弯曲半径不小于两倍线宽时，`BUTT` 和 `ROUND` 端点边上的像素，覆盖率最多差 0.36（`style_stroke_curves` 的上限，参考是精细展平的曲线）；弯得更急时差别更大，弯曲半径小于线宽时能看出来。折线里小于 20° 的拐弯也当成曲线：拐角旁边的 `BUTT` 端点是斜的。拐角尖于约 30°、或者每段短于两倍线宽时，带虚线或修剪过的折线会缺几个像素（KI-2220）；实线不会。`SQUARE` 端点在曲线上沿曲线延伸，不沿切线。形状与自己相交处，半透明的线会叠两次，和已有的描边一样；弯曲半径接近半个线宽时，拐弯内侧也会这样。
8. **边框**：宽度按像素对齐，不为 0 的至少一个像素。相邻两边颜色相同时没有缝。相对两边的宽度之和超过矩形时按比例缩小；圆角的缩小规则与圆角矩形相同。

**实现**

- 顶点着色器和实例格式用现有的（`vs_main`，128 字节），只新增像素着色器 `render2d_stroke.hlsl`、`render2d_border.hlsl`。一条线、一个矩形、圆角矩形、圆或圆弧都是一个实例；折线和展平后的路径每段直线一个；CPU 不拆虚线。没有旋转的大矩形画成四条边带，内部不画：手机上内部的像素差不多和线上的一样贵，全屏的选框要十几毫秒。边带在像素之间切开，每个像素只属于一条。
- 像素着色器算出沿线的位置，用虚线长度的前缀和直接求覆盖率，循环次数只取决于数组长度，与段数无关。圆头只看像素前后各最近的一个，在循环之后算。相邻两段沿角平分线划分像素。超出其中一段的末尾时，角平分线说明不了什么：那里，只有另一段完整地盖住这个像素，才让给它；两段都盖住时归近的一段。所以每个像素只属于一段，半透明时没有重叠，只有一段的边缘落在另一段里面时，边缘的一个像素会叠到。
- 虚线、修剪和画笔的参数放在 16 KB 的样式表（uniform）里，实例只存编号；同一张表里的线、矩形和圆弧合成一次绘制，样式不同也行。折线和路径的几何可能留到以后的帧，存不了编号，所以绑定的表从它自己的样式开始，每个形状各画一次。
- 不用新功能（实线、不修剪、没有抖动和变换的画笔）的矩形、圆角矩形、正圆、圆弧和直线转给已有的函数，像素相同。其他椭圆不转：已有的函数把细长的椭圆画错了（KI-2221），转过去的话，修剪动画的最后一帧会跳。折线和路径也不转：边缘上有些像素与已有的函数不同，`ROUND` 接头的折线用已有的函数画，两端总是圆头。
- 不少于 256 段的折线和路径，把实例缓存到 GPU 缓冲区，键是点、变换和线型。只有偏移、修剪、颜色变化时，只更新样式表。缓存最多 8 MB，8 帧不用就释放；放不下、或者建不出缓冲区时，照常每帧写入。

### 5.3 填充：精确 C API（#13, #52，2026-12-27 审定）

```c
#define LNV_PAINT_DIAMOND_GRADIENT 4u      /* LnvCanvasPaint only: |x| + |y| = radius around p0; `angle` turns it */
#define LNV_PAINT_PATTERN 5u               /* LnvCanvasPaint only: an image that repeats */

#define LNV_CANVAS_PAINT_NO_DITHER 0x1u    /* gradients: leave the steps between two colours as they are */

/** LnvPaint with more kinds and a transform. @stability experimental */
typedef struct LnvCanvasPaint {
    uint32_t size;                   /* = sizeof(LnvCanvasPaint) */
    uint32_t flags;                  /* LNV_CANVAS_PAINT_* */
    LnvPaint paint;                  /* PATTERN: `color` multiplies the image, white = as it is */
    LnvMat3 transform;               /* affine: from the space of the paint to that of the shape */
    LnvRender2DImage image;          /* PATTERN */
    LnvRect tile;                    /* PATTERN: where one copy lies, in the space of the paint; w or h 0 = one DIP for
                                      * each pixel of the image */
    LnvFilterTileMode tile_x, tile_y;
    LnvCanvasSampling sampling;
} LnvCanvasPaint;

LNV_INLINE LnvCanvasPaint lnv_canvas_paint_from(LnvPaint paint);          /* identity transform */
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_solid(LnvColor8 color);
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_pattern(LnvRender2DImage image);   /* repeats, linear */
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_diamond(LnvVec2 center, float radius, const LnvGradientStop *stops,
                                                   uint32_t stop_count);

/** Fill a shape (RECT, ROUNDED_RECT, ELLIPSE or PATH) with every LnvCanvasPaint. @return void (errors recorded on canvas).
 * @ownership Borrows its arguments for the call. @thread owner thread @stability experimental */
LNV_API void lnv_canvas_fill_shape(LnvCanvas *canvas, const LnvCanvasShape *shape, const LnvCanvasPaint *paint);

/* ---- Mesh gradient ---- */
#define LNV_CANVAS_MAX_MESH_SIZE 8u

typedef struct LnvCanvasMeshGradient {
    uint32_t size;                   /* = sizeof(LnvCanvasMeshGradient) */
    uint32_t flags;                  /* LNV_CANVAS_PAINT_NO_DITHER */
    LnvRect rect;                    /* where the points lie when `points` is NULL: evenly, with the corners at its corners */
    uint32_t columns, rows;          /* 2..LNV_CANVAS_MAX_MESH_SIZE points */
    const LnvVec2 *points;           /* columns * rows, DIP, row by row; or NULL. Copied */
    const LnvColor8 *colors;         /* columns * rows. Copied */
} LnvCanvasMeshGradient;

LNV_INLINE LnvCanvasMeshGradient lnv_canvas_mesh_gradient_default(LnvRect rect, uint32_t columns, uint32_t rows,
                                                                  const LnvColor8 *colors);

/** Draw a smooth surface through coloured points. For another outline push a clip. @return void (errors recorded on canvas).
 * @ownership Borrows its arguments for the call. @thread owner thread @stability experimental */
LNV_API void lnv_canvas_draw_mesh_gradient(LnvCanvas *canvas, const LnvCanvasMeshGradient *mesh);
```

1. `LnvPaint` 自己不接受新的种类：已有的函数遇到 4、5 仍然记录 `LNV_ERR_INVALID_ARGUMENT`。
2. **变换**对所有种类有效，椭圆形的径向渐变、倾斜的图案都用它。不可逆时什么都不画，和 SVG 的 `gradientTransform` 相同。
3. **图案**：图像在图集里也能平铺，接缝处按相对的那一边插值，没有缝。`DECAL` 之外是透明的。棋盘格用 2×2 的图像、`tile` 设成两格大小、`NEAREST`。和 `lnv_canvas_draw_image` 一样没有 mipmap：缩小一半以上会有锯齿。
4. **抖动**：新函数画的渐变默认抖动，已有函数的结果一位都不变。幅度是 8 位目标的 ±0.43 级（半级的 7/8；正好半级时，NVIDIA 显卡上的纯色会有一部分像素差一级，因为它不在正好一半处舍入），图样由像素位置决定，各后端相同，不随时间变化；纯色处和浮点目标上没有作用。抖动加在颜色上，不改 alpha。
5. **网格**：曲面通过每个点。位置用 Catmull-Rom，颜色用保单调的三次插值，所以不会出现两种颜色之外的颜色；颜色在预乘的 sRGB 编码值里插值，与其他渐变相同。点可以每帧移动，几何在 GPU 上算。网格折叠时后面的格子盖住前面的。外边缘有抗锯齿。`points` 为 NULL 时矩形按像素对齐，规则与 `lnv_canvas_fill_rect` 相同。它不是画笔，不能用来描边。
6. 只有 `RECT`、`ROUNDED_RECT`、`ELLIPSE`、`PATH` 能填充，别的形状记录 `LNV_ERR_INVALID_ARGUMENT`。

**实现**：形状仍由已有的函数记录，再给记录下来的那一项换上 `render2d_fill.hlsl` 和样式，所以边缘与已有的填充相同。渐变的颜色在着色器里按色标直接算，不用已有的 256 级、8 位渐变纹理：那里已经舍入过，抖动不起作用。图案自己取四个像素插值，因为采样器不知道图像在图集里的边界。`render2d_mesh.hlsl` 每格一个实例，在顶点着色器里求曲面（每格 1 到 32 步，按弯曲程度定，三角形与曲面最多差约 0.15 像素），在像素着色器里求颜色；点每帧都动时，每帧上传样式表和每格 128 字节。只需要已有画笔、又写了 `NO_DITHER` 或是纯色时，直接转给已有的函数。

### 5.4 渐隐边缘：精确 C API（#15，2026-12-27 审定）

```c
/**
 * Begin a layer whose edges fade out, for content that goes on beyond them. Nothing is drawn outside `rect`. `widths` says how far
 * from each edge the content reaches its full opacity, in DIP; 0 = that edge does not fade, and if all are 0 this is only
 * a clip. Ends with lnv_canvas_pop.
 * @return void (errors recorded on canvas).
 * @ownership Value arguments.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_push_edge_fade(LnvCanvas *canvas, LnvRect rect, LnvInsets widths);
```

UI 部分（属性编号 183 分配给 `edgeFade`）：

```c
/* ui_custom.h */
/**
 * For the `draw` of a class that is based on ScrollArea: clip to LnvScrollState.view, with the fade that `edgeFade` asks for.
 * Draw the content, then call lnv_canvas_pop.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD; nothing is pushed then.
 * @ownership Borrows its arguments.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_push_view(const LnvUi *ui, LnvNode node, LnvCanvas *canvas);
```

1. **渐隐**是线性的，和 `LNV_FILTER_FADE` 相同；角上是两个方向相乘。相对两边的宽度之和超过矩形时按比例缩小。
2. **属性 `edgeFade`**：Float，DIP，默认 0，可绑定、可动画；`ScrollView`、`ListView`、`TreeView`、`TableView`、`TextArea`、`ScrollArea` 都有。
3. 某一边的宽度是 `min(edgeFade, 朝那一边还能滚动的距离)`：滚到头时是 0，离开时随滚动距离连续变宽，不需要单独的动画，所以减少动画时也一样。左右按几何方向，从右到左时跟着内容走。被手指拉过头时那一边不渐隐。
4. 只有内容渐隐，背景、边框、焦点框、滚动条和 `TableView` 的表头不变。渐隐从内容被裁掉的地方开始，也就是边框的内侧，不在 `padding` 和 `contentInsets` 处：滚动的内容会经过它们。自己写了 `draw` 的派生类，基类的行、表头和边框都不画，内容照样渐隐。
5. 不渐隐时没有多余的图层。渐隐时多一个视口大小的图层。
6. **宽度全是 0 时只是裁剪**，不是图层。外面有不透明度、里面有互相重叠的半透明内容，或者里面用了会清掉背景的混合模式（`DST_IN`、`SRC` 等）时，这两者看起来不同，渐隐开始和结束时会跳一下。需要时应用自己在外面加一个 `lnv_canvas_push_layer`。默认不加，因为滚到头的列表是常态，那时不该多付一个图层。

**实现**：不新增着色器。`lnv_canvas_push_edge_fade` 压入一个裁剪和一个普通图层，在栈条目里记下弹栈用的函数指针；`lnv_canvas_pop` 弹这一层之前，先用已有的线性渐变在图层里画最多四个矩形，混合方式是擦除。界面部分以后总会带上这几行代码，但不会带上新的着色器。

### 5.5 文字效果、装饰与逐字形动画（#16, #59, #60）

- **装饰线**（上划线，波浪、虚线、双线，粗细与偏移）：精确接口在 `RFC-0045` §4（2026-12-28）。
- **文字效果**：通过字形轮廓 + §3.2 滤镜/填充实现多层文字阴影、外发光、内外描边字、渐变/图片填充文字以及可变字体轴动画（`LnvFontVariation` 插值）。
- **独立装饰线、跑马灯与逐字形排版（#60，Rev 2 补充）**：`LnvTextLayout` 新增只读查询接口返回字形/字簇/词/行边界矩形，支持逐字形绘制回调（局部 `LnvMat3`、`opacity`、`blur_sigma`、`color_override` 或裁剪进度）与卡拉 OK 扫色。`Text` 控件溢出模式新增**无缝跑马灯**（文字超长时复制一份循环平移 + 裁切，供音乐播放器超长标题使用，遵守 WCAG 2.2.2 暂停开关）。

---

### 5.6 画布的错误、渐变的名额和大量曲线（KI-2190、2191、2201、2202；2026-12-27 审定并实现）

起因：一个没有看过源码的 AI 只用 SDK 写节点图编辑器。画 1000 条连线要 35 毫秒；用到第 257 种渐变，或者临时内存超过 256 MiB 时，整个窗口这一帧都不见了。

#### 5.6.1 一个命令画不了，只少这一个（修订 RFC-0007 的错误模型）

现在画布记下第一个错误，之后的调用全部忽略，`lnv_render2d_end` 返回这个错误，什么也不画。改成按错误的种类分：

| 错误 | 例子 | 结果 |
|---|---|---|
| 只与一个命令有关：`LIMIT_EXCEEDED`、`INVALID_ARGUMENT`、`STALE_HANDLE`、`UNSUPPORTED` | 路径太大、NaN、图像已经销毁、混合模式没有编进来 | 丢掉这个命令，其余照画。`lnv_render2d_end` 返回 `LNV_OK` |
| 与整帧有关：`OUT_OF_MEMORY`、`DEVICE_LOST`、`PRECONDITION` | 没有内存、设备丢失、push 没有配对的 pop | 和现在一样：什么也不画，`lnv_render2d_end` 返回错误 |

1. **`lnv_render2d_end` 返回 `LNV_OK` 表示画好了。** 宿主看到错误通常就不要这一帧了；画好了还返回错误，窗口照样会空一帧。
2. **push 失败**：到它的 pop 为止，里面的内容都不画，pop 照常配对。裁剪没有生效还照画，会盖住别的控件。状态栈满了（64 层）以后的 push 也这样处理。
3. **一次临时内存太大**：`lnv_gpu_frame_alloc` 的 256 MiB 是一次分配的上限，这时丢掉要求它的那个命令。整帧的实例数据超过它时分几次分配，不失败。
4. **查得到**：`lnv_canvas_error` 返回第一个错误，两类都算；`lnv_context_last_error` 是它的文字。`LnvRender2DStats` 末尾加两个字段：

```c
    uint32_t dropped_commands;       /* commands that could not be drawn; the rest of the frame is there */
    uint32_t approximated_gradients; /* commands with only the first and the last colour of their gradient: gradient_cache_size was used up */
    /* 2026-12-31, for measuring on phones (T7-IOS-01): */
    uint32_t layer_textures;         /* temporary textures behind layers and filter_passes */
    uint64_t layer_bytes;            /* their memory */
    int64_t end_ns;                  /* how long lnv_render2d_end took, on the CPU */
    uint32_t render_passes;          /* what the GPU was given, with the target: passes that are drawn side by side count once (§3.8) */
```

5. **日志**：每种错误（函数加原因）第一次出现时记一条 `ERROR`；连续每帧都有时不再记，隔 600 帧没有出现过才重新记。 不记日志的那些帧里，`lnv_context_last_error` 照样是这个错误的文字；为此 Core 有一个内部函数 `lnv_context_note_error_`（`src/core/context_internal.h`），只给 Render2D 用。
6. **文字写明超出了哪个上限和现在的值**，例如 `lnv_canvas_stroke_path: 5000 separate parts, at most 4096`，不再是 `tessellation failed`。头文件的上限与真的一致：点数不超过 `LNV_CANVAS_MAX_PATH_POINTS` 的路径都能描边，曲线切细以后也算在内；做不到的写明。

7. **角在无穷远的图形**算 `LIMIT_EXCEEDED`，只丢它自己。数字在 DIP 里有限，乘上缩放以后可能不是；软件设备（WARP）遇到这样的三角形永远画不完，程序停在等 GPU 的地方。以前一有错误就整张不画，很少碰到。
8. 先读错误再调用 `lnv_render2d_end`：结束时提交成功会清掉 `lnv_context_last_error`。

`lnv_ui_draw` 照样返回 `lnv_canvas_error`，但是 `Lunivect::App` 不再因为第一类错误放弃一帧。

**隔开别人写的代码。** 应用自己的控件在 `draw` 里少写或多写一个 pop，会是 `PRECONDITION`，毁掉整个窗口。所以栈里可以放一个 guard：

```c
/* `who` is borrowed until the guard is popped. */
LNV_API void lnv_canvas_push_guard(LnvCanvas *canvas, const char *who);
LNV_API void lnv_canvas_pop_guard(LnvCanvas *canvas);
```

- 普通的 `lnv_canvas_pop` 弹不过 guard，只记错误。`lnv_canvas_pop_guard` 先弹掉里面多出来的层，再弹自己。少弹和多弹各记一条日志，画布照画。
- guard 里的错误文字前面都有 `who`。可以嵌套。
- 不占 `LNV_CANVAS_MAX_STACK_DEPTH` 的 64 层，另有 16 个位置；超过时和别的 push 失败一样，到它的 pop 为止不画。
- 界面把每个控件的 `draw` 和 `lnv_ui_canvas_set_draw` 的回调包在一个 guard 里，`who` 是控件的类名。
- 没有 guard 时多写一个 pop，或者多写一个 `lnv_canvas_pop_guard`，仍然是 `PRECONDITION`，整张不画。

#### 5.6.2 双色渐变不占名额

- 只有两个颜色、位置是 0 和 1 的线性、径向、圆锥渐变（绝大多数）：颜色直接放进实例，由着色器插值，不进渐变表，一帧里多少种都行。与原来的像素最多差 1 级，因为渐变表本身是 8 位的。
- 其他渐变还用渐变表（`gradient_cache_size`，默认 256 行）。用满以后，新的渐变只用第一个和最后一个颜色，走上面那条双色的路，记一条日志，计入 `approximated_gradients`；不算丢掉，也不影响别的命令。

#### 5.6.3 `lnv_canvas_stroke_path` 的代价（KI-2202、KI-2190）

实线的路径按当前缩放切成直线段，每段一个 128 字节的实例，与折线走同一条路，不再展开成三角形（现在一条曲线约 30 KB）。相邻两段沿角平分线分开像素，每个像素只属于一段，所以半透明的线没有重叠的接头，宽度也正确。`BEVEL` 接头、超过 `miter_limit` 的尖角和比线宽还急的弯做不到，仍然用三角形，宽度一并改正。比一个像素细的线画成一个像素宽、按比例变淡。

曲线和以前一样切成离它不超过 0.25 像素的直线。整条路径的点数不超过 `LNV_CANVAS_MAX_PATH_POINTS` 就都能描边；切细以后太多时，公差每次放宽到 4 倍再试，最多 5 次。

实测（MSVC Release，D3D11，800 × 600，1000 条曲线切成 12 000 段；整帧到 GPU 画完，括号里是 CPU 从 `begin` 到 `end`）：软件设备 10 毫秒（3.6），NVIDIA 显卡 2.9 毫秒（2.3）；改之前的报告是 35 和 13。同样多点的 `lnv_canvas_stroke_polyline` 是 12（4.7）和 3.2（2.6）。**“软件设备 2 毫秒以内”没有达到**：12 000 个 128 字节的实例，记录和上传就要 3.6 毫秒。

#### 5.6.4 一次画许多条曲线

```c
#define LNV_CANVAS_MAX_CURVES 65536u /* in one call */

typedef struct LnvCanvasCurve {      /* a cubic Bezier curve */
    LnvVec2 p[4];                    /* DIP: start, two control points, end */
    LnvColor8 from, to;              /* sRGB, straight alpha: at p[0] and at p[3]; in between by the parameter of the curve */
    float width;                     /* DIP; 0 or less: not drawn */
} LnvCanvasCurve;

/**
 * Stroke many cubic Bezier curves: the wires of a node graph, a timeline, a chart. For thousands of them this costs a fraction of
 * lnv_canvas_stroke_path. They are drawn in the order of the array, their ends are cut straight, and those outside of the clip
 * cost next to nothing. The number of colours is not limited.
 * A curve with a number that is not finite, or more than 1e9 pixels away, is left out, and the canvas records
 * LNV_ERR_INVALID_ARGUMENT; the others are drawn.
 * @param curves Borrowed for the call; `count` at most LNV_CANVAS_MAX_CURVES (else LNV_ERR_LIMIT_EXCEEDED, and nothing is drawn).
 * @return void (errors recorded on canvas).
 * @ownership Borrows `curves` for the call.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_stroke_curves(LnvCanvas *canvas, const LnvCanvasCurve *curves, uint32_t count);
```

1. **实现**：每条曲线一个 64 字节的实例；它自己的顶点着色器把曲线展成一条带子，CPU 只做检查和裁剪。带子只要盖住曲线就行（3 到 64 段，离曲线不超过 2 像素），像素着色器再用两步牛顿法求出离曲线最近的点，所以段数少也光滑，放大了也一样。连续的曲线合成一次绘制；段数不同时，浪费不多就统一用多的那种，次序总是数组的次序。
2. **按需付体积**：着色器放在单独的文件里，不调用的程序不带，加进链接检查。
3. **粗细**与已有的线相同：细于一个像素时变淡，不消失。
4. 端点只有直切一种。节点图的端点在接口圆点下面看不见；切线连续的几条首尾相接时没有缝。要圆头、虚线、修剪、图案的用 `lnv_canvas_stroke_shape`。
5. 半透明的曲线与自己相交处会叠两次；弯曲半径小于半个线宽时，拐弯内侧也会。
6. 图层、裁剪、变换、透明度、`push_blend` 与其他命令相同。
7. **目标**：视野里 10 000 条 60×30 像素的曲线，软件设备 10 毫秒以内；视野外的 10 000 条 0.5 毫秒以内。

   实测（条件同上，10 000 条，各跑三次；括号里是 CPU 从 `begin` 到 `end`）：

   | | 软件设备 | NVIDIA 显卡 |
   |---|---|---|
   | 视野里 | 机器空闲时 20 到 22 毫秒，占用一半时 29 到 31（2.0 到 2.3） | 1.8 到 2.1 毫秒（1.2 到 1.6） |
   | 视野外 | 1.0（0.7） | 1.0（0.7） |

   **两个目标都没有达到。** 软件设备上单是三角形就要约 8 毫秒，其余是像素。CPU 的数里有基准自己填 640 KB 数组的时间。应用在真显卡上付的是括号里的那部分。

**没有采用的**：`lnv_canvas_gradients_left`（控件之间仍然要互相猜）；曲线带任意画笔（一条一支画笔就不能合成一次绘制）；返回丢掉了哪几个命令的列表（日志和计数够用）。

## 6. 2D/3D 变换、粒子与 UI 集成

### 6.1 2D 透视、3D 层空间与 `Render3D` 嵌入（#17, #61）

- `LnvCanvasLayer` 尾扩展支持 `const LnvMat4 *transform3d`（4×4 行/列主序遵循 `core/math.h` 约定）与标志 `LNV_LAYER_3D_PRESERVE`（嵌套 3D 子图层共享深度缓冲/空间并按质心或平面序排序）、`LNV_LAYER_3D_BACKFACE_HIDDEN`（背面剔除）。
- UI 命中测试对祖先链 4×4 逆矩阵投影射线执行反向映射，保证翻转/倾斜卡片上的按钮精确可点；**IME 候选框与预编辑下划线位置亦须经过完整 2D/3D 变换映射后再上报平台**（`dr-addendum` B.3，同步在 `RFC-0030` 注明）。
- **UI 嵌入 `Render3D` 视图节点**：当启用 `LNV_ENABLE_RENDER3D` 时提供 `Render3DView` 控件（与 `Viewport3D` `T6-VAL-01` 衔接），将离屏 3D 渲染目标合入 UI 树并转发指针/滚轮/拾取事件。
- 全息/镭射箔卡片预设：通过 §3.2 `LNV_FILTER_CUSTOM` 读取归一化指针坐标与可选陀螺仪倾角 uniform。

### 6.2 2D UI 粒子系统（#19, #43, #62）

独立于 `Lunivect::Render3D`（可抽出纯 CPU 数学/RNG/曲线无依赖内部头供 2D/3D 共享，不增加模块依赖边）：

- **发射器形状**：点、线段、矩形、椭圆，以及**按图片或文字 alpha 采样发射**（“粒子文字”、“图标散开”）；支持拖尾发射器、恒定速率发射与一次性爆发（burst）。
- **渲染方式**：图片精灵、序列帧动画图集、任意 UI 节点作为粒子（带数量上限）、自定义着色器。
- **作用力、方向分布与生命周期（Rev 2 补充）**：重力、吸引/排斥点、摩擦衰减、卷曲/湍流噪声、随机游走、寿命曲线、碰撞边界；补充指向目标点的速度分布（`TargetDirection`）、组合速度分布（`CumulativeDirection`）与按区域生效的作用力（对齐 `QtQuick.Particles` 类型结构，注：实现前核对 `CustomParticle` 等确切类型清单）。
- **粒子文字散开/重组（#62）**：记录每个采样粒子的原始锚点，支持弹簧回归与指针靠近斥力场。
- **硬上限**：单发射器默认上限 `4096` 粒子（移动端可配 `1024`），分配仅发生在创建/扩容时，稳态步进零堆分配。

### 6.3 UI 属性、主题令牌、Layout 语法与吸顶（#5, #66, #67）

> `filter`、`backdropFilter`、`boxShadow`、令牌与布局写法以 §6.4 为准（2026-12-23）；`material` 与 `elevation` 不做成属性，理由见那里。

- **UI 节点属性**（`ui_widgets.h` 增量新增，`@stability experimental`）：`filter`、`backdropFilter`、`boxShadow`（多层列表，支持 `inset`）、`material`（`none` / `acrylic` / `mica` / `glass`）、`transform3d`；对应属性标记 `LNV_PROP_ANIMATABLE`。
- **主题令牌与默认风格**：增加材质、阴影层级（elevation `0..5`，每级由环境光阴影与主光阴影两层组成，可选表面着色，即双光源海拔阴影）与发光颜色语义令牌；默认 Dark/Light 主题对弹出层、菜单、Toast 与侧边栏提供可选材质样式开关。
- **Layout 语言语法**：扩展 `.lnvl` / `.lnvlb` 解析、语义校验与编码器，支持上述属性声明与值字面量（保留向后兼容与 fuzz 语料）。
- **吸顶定位（#66）**（以 `RFC-0050` 为准）：归属 `Lunivect::UI` 布局引擎（见 OQ-7），新增 `sticky` 布尔属性与 `stickyOffset` 长度属性；在 `ScrollView` / `ListView` 的渲染与命中阶段按当前滚动偏移钳制分组标题位置，不触发布局重算。
- **磁吸与自定义光标层（#67）**：提供磁吸偏移修饰器（指针距中心 `< radius` 时按阻尼曲线微移）及独立顶层平滑跟随光标渲染层（遵守“减少动画”）。

### 6.4 `T6-FX-10` 第 1 部分精确接口：控件的阴影、滤镜与毛玻璃（Claude，2026-12-23）

`T6-FX-10` 太大，拆成几步，每步一个 PR。第 1 部分只依赖已经合入的 `T6-FX-03`、`T6-FX-05`，内容是所有软件都用得到的三个属性、对应的主题令牌，以及“减少透明效果”。其余各步的精确接口另行定稿：液态玻璃控件（第 2 部分）、吸顶（第 3 部分）、`transform3d`（随 `T6-FX-08`）、磁吸与光标层、§8 的动效。

**相对 §6.3 的两处改动**

- 不做 `material` 枚举。毛玻璃就是 `backdropFilter` 加一个半透明的 `background`，两者都可以取自令牌；再加一个枚举等于同一件事有两种写法。`mica` 是系统的窗口材质，归 §7.2。液态玻璃的参数多，还要和相邻的玻璃融合，一个枚举值说不清，归第 2 部分。
- 不做 `elevation` 属性。阴影层级就是五个令牌 `shadow.1`～`shadow.5`。

#### 6.4.1 属性

| 属性 | 声明在 | 类型 | 默认 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `filter` | `Node` | `Filters` | 空 | 作用于节点自己和全部子节点画好以后的整体 |
| `boxShadow` | `Control` | `Shadows` | 空 | 沿边框盒与 `cornerRadius` 的阴影，可多层，可朝内 |
| `backdropFilter` | `Control` | `Filters` | 空 | 作用于边框盒与 `cornerRadius` 之内、节点背后的画面 |

三者都只影响绘制（`affects: render`），不影响布局和命中，不继承，可动画，不可绑定（模型里没有这两种类型；令牌、样式和状态规则都可用）。

#### 6.4.2 值类型（`ui.h`）

```c
#define LNV_VALUE_SHADOWS 21u       /* list of LnvUiShadow */
#define LNV_VALUE_FILTERS 22u       /* list of LnvFilterOp (render2d.h) */

#define LNV_UI_MAX_SHADOWS 8u
#define LNV_UI_SHADOW_INSET 0x1u    /* inside the border box, over the background and under the border */

/** One shadow of a control. Array element, so without a `size`. @stability experimental */
typedef struct LnvUiShadow {
    LnvVec2 offset;                 /* DIP */
    float blur;                     /* as in LnvBoxShadow: CSS blur radius in DIP, sigma = blur / 2, >= 0 */
    float spread;                   /* DIP; grows the shape, negative shrinks it; for INSET it narrows the opening */
    LnvColor8 color;
    uint32_t flags;                 /* LNV_UI_SHADOW_INSET */
} LnvUiShadow;

/* in the union of LnvValue: */
        struct {
            const LnvUiShadow *items;   /* the first one lies on top, as in CSS */
            uint32_t count;             /* 0..LNV_UI_MAX_SHADOWS */
        } shadows;
        struct {
            const LnvFilterOp *items;   /* applied in order */
            uint32_t count;             /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
        } filters;

LNV_INLINE LnvValue lnv_value_shadows(const LnvUiShadow *items, uint32_t count);
LNV_INLINE LnvValue lnv_value_filters(const LnvFilterOp *items, uint32_t count);
```

- `lnv_node_set` 复制数组；`lnv_node_get` 返回的指针借用到这个属性下一次改变为止，与 `BRUSH` 的 `stops` 相同。
- 设置时就检查：非有限数、负的 `blur`、未知 `flags` 或滤镜种类、`LnvFilterOp` 里画布会拒绝的参数返回 `LNV_ERR_INVALID_ARGUMENT`；超过上限返回 `LNV_ERR_LIMIT_EXCEEDED`。画布的检查做成内部共用函数，两边不能各写一份。绘制时不再可能因参数出错。
- `LnvValue` 的大小不变。
- `LNV_FILTER_COLOR_LUT` 引用的纹理是借用的，应用保证它活到属性改变或节点销毁。只能从 C 设置，布局和主题里没有写法。

#### 6.4.3 朝内的阴影（`render2d.h`）

```c
/**
 * Draw a shadow that falls inside `rect` (with `radii`) from its edge, as CSS `box-shadow: inset` does; nothing is
 * drawn outside. `spread` narrows the opening, a negative one widens it.
 * @return void (errors recorded on canvas).
 * @ownership Borrows `shadow` for the call.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_draw_inset_shadow(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii,
                                          const LnvBoxShadow *shadow);
```

与 `lnv_canvas_draw_box_shadow` 用同一条管线，解析计算，不开图层，不打断批次。

#### 6.4.4 绘制顺序

变换 → 透明度 → `filter` 的图层 → **朝外的 `boxShadow`** → 节点自己的裁剪 → `backdropFilter` → `background` → **朝内的 `boxShadow`** → `borderBrush` → 控件自己的绘制 → 子节点。

- 朝外的阴影画在节点自己的裁剪之外（`clip = true` 的卡片照样有阴影），但在祖先的裁剪之内。边框盒之内不画（和 CSS 一样，半透明的背景后面看不到自己的阴影）。
- `backdropFilter` 看得到什么，以 `lnv_canvas_draw_backdrop` 的说明为准：同一画布上在它之前画的一切，直到最近的带透明度、混合或滤镜的图层。所以父节点有 `filter` 时，子节点的毛玻璃只看得到父节点的内容。
- `filter` 的图层范围是子树中可见节点的边框盒（连同阴影够到的地方）的并集，再向外 16 DIP，与当前裁剪相交；`clip = true` 时子节点只算到自己的边框盒为止。控件画到这个范围以外的部分会被切掉。
- 节点有 `filter` 时，`opacity` 作为图层的透明度，不再逐个图元相乘。
- 画布最多嵌套 `LNV_CANVAS_MAX_LAYER_DEPTH` 层，超出是错误，整个界面都画不出来。已经有 6 层时 `filter` 不生效，内容照画，每个 `LnvUi` 记一次警告日志；到 8 层时圆角裁剪改用方角（旋转或倾斜的子树除外，KI-2012）。层数问画布，不由 `LnvUi` 数：应用在外面开的图层和一层套一层的圆角裁剪也占层数。

#### 6.4.5 动画

- `Shadows`：两边逐层对应插值 `offset`、`blur`、`spread` 和颜色（和 `Color` 属性的动画用同一种插值）。层数不同时，少的一边补上 alpha 为 0、其余参数（包括 RGB）和对面相同的层，于是阴影淡入淡出。对应的两层一个朝内一个朝外时，两层都当作和“没有”之间插值（总层数超过上限时直接跳到终点）。
- `Filters`：种类序列相同就逐参数插值；一边为空时，另一边的每一步都和它“没有作用”的参数插值（模糊 σ=0、阴影与描边颜色透明、矩阵为单位阵、噪点 0、辉光强度 0、查表 `amount` 0、渐隐两端不透明度 1、膨胀半径 0）；其余情况直接跳到终点。整数、枚举和 `flags` 取终点的值。
- 中途换目标时，从当前显示的值开始。
- `animation.h` 不变：`LnvUi` 自己保存起点和终点，动画驱动只推进一个 0..1 的进度。主题过渡和 `lnv_node_animate_to` 都支持；`lnv_node_animate` 的关键帧是 `LnvAnimValue`，装不下这两种值，按现有的类型不符规则返回 `LNV_ERR_INVALID_ARGUMENT`。

#### 6.4.6 布局语言与主题的写法

两种文件用同样的键。`.lnvl`：

```lua
boxShadow = { { y = 4, blur = 12, color = "#00000066" }, { y = 1, blur = 0, color = "#FFFFFF22", inset = true } }
boxShadow = token "shadow.3"
backdropFilter = { { type = "blur", sigma = 20 }, { type = "saturate", amount = 1.3 } }
filter = { { type = "saturate", amount = 0 } }   -- 灰掉一整块
```

- 阴影：`x`、`y`、`blur`、`spread` 默认 0，`inset` 默认 `false`，`color` 必填。`{}` 是“没有阴影”。
- 滤镜：`type` 必填，其余的键：

| `type` | 键（默认） | 对应 |
| :--- | :--- | :--- |
| `blur` | `sigma`（必填） | `lnv_filter_blur` |
| `saturate` | `amount`（必填；0 = 灰，1 = 不变） | `lnv_filter_saturate` |
| `brightness` | `amount`（必填；1 = 不变） | `lnv_filter_gain_offset(amount, 0)` |
| `contrast` | `amount`（必填；1 = 不变） | `lnv_filter_gain_offset(amount, 0.5 − 0.5·amount)` |
| `matrix` | `m`（必填，20 个数） | `lnv_filter_color_matrix` |
| `dropShadow`、`innerShadow` | `x`、`y`（0）、`sigma`（0）、`spread`（0）、`color`（必填）、`intensity`（1） | `u.shadow` |
| `outline` | `outer`、`inner`（0）、`color`（必填） | `u.outline` |
| `noise` | `amount`（必填）、`size`（1）、`seed`（0）、`color`（`false`） | `u.noise` |
| `bloom` | `radius`（必填）、`intensity`（1）、`threshold`（0）、`softKnee`（0.5）、`tint`（白色） | `u.bloom`（§3.4） |

- 滤镜用 σ 而阴影用 `blur`，是照搬 C 接口和 CSS 的习惯：CSS 的 `blur(8px)` 的 8 就是 σ，`box-shadow` 的 8 是 2σ。键名不同，免得有人以为是一回事。
- 未知的键、重复的键、超出范围的数是编译错误，沿用 `LNVL` 现有的错误码。`null`／`nil` 清除本地值。
- `.lnvlb` 新增两种值；旧版本读到它们按“未知的值种类”拒绝，不能崩溃，也不能当成别的值。fuzz 语料补上这两种值。
- 主题 JSON：`"type": "Shadows"` 与 `"type": "Filters"`，值是同样的键组成的数组。

#### 6.4.7 令牌与默认主题

| 令牌 | 类型 | 深色 / 浅色 | 高对比度 | 用在 |
| :--- | :--- | :--- | :--- | :--- |
| `shadow.1`～`shadow.5` | `Shadows` | 两层：贴近的环境光阴影和偏下的主光阴影，逐级变大 | 空 | 1 卡片，2 悬停的卡片，3 菜单、下拉列表、提示，4 命令面板、Toast，5 对话框 |
| `material.popup` | `Filters` | 空 | 空 | 菜单、下拉列表、提示、命令面板的 `backdropFilter` |
| `material.dialog` | `Filters` | 空 | 空 | 对话框的 `backdropFilter` |
| `material.acrylic` | `Filters` | 模糊 σ 20、饱和度 1.25、噪点 0.02 | 空 | 现成的毛玻璃配方，默认没有控件引用 |

- 弹出层默认有阴影（一个弹出层多两个图元），**默认没有毛玻璃**：它要把背后再画一遍，应用自己决定要不要花这个钱。
- 整个应用的菜单改成毛玻璃，只要在自己的主题里覆盖两个令牌：`material.popup` 和半透明的 `color.surface.menu`。不用逐个控件设置。
- 数值先按上面的描述取，用截图给负责人看过再定稿。

#### 6.4.8 减少透明效果

- `platform.h`：`LnvSystemPrefs` 按 §7.3 追加 `reduced_transparency` 与 `KNOWN` 位，从 `T6-FX-09` 提前到这里做；Windows、macOS 有实现，Android 与 Linux 保持“未知”。iOS 还没有平台后端，由宿主填这个字段（2026-12-24 修订：原文写的是 iOS 有实现）。
- `app.h` 随系统设置通知每个窗口的 `LnvUi`，和 `reduced_motion` 走同一条路。
- 应用不想跟随系统时用现有的接口，不为它加 `LNV_APP_PREFS_NO_AUTO_*`（2026-12-24 修订：原文没有写；现有的两个 `NO_AUTO` 标志只管高对比度和减少动画，不影响这里）：建好窗口以后调用 `lnv_ui_set_reduced_transparency(ui, false)`，在自己的 `event` 回调里收到 `LNV_EVENT_SYSTEM_PREFS_CHANGED` 时再调用一次。`lnv_app` 先照系统设好再调用回调，所以应用设的值有效。
- `ui.h`：

```c
/** Tell the UI that the user wants less transparency: controls with a `backdropFilter` get an opaque ground instead.
 * lnv_app does this by itself, before it calls the `event` callback of the application, which can set it back there.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`. @thread owner thread @stability experimental */
LNV_API LnvResult lnv_ui_set_reduced_transparency(LnvUi *ui, bool reduced);
/** @return Whether that is on; false for NULL. @ownership Borrows `ui`. @thread owner thread @stability experimental */
LNV_API bool lnv_ui_reduced_transparency(const LnvUi *ui);
```

- 打开时，有 `backdropFilter`（非空）的控件不画毛玻璃，先用 `color.surface`（强制不透明）填满边框盒，再照常画 `background`。`filter` 与 `boxShadow` 不受影响。
- 库按 `LNV_RENDER2D_FILTERS=OFF` 构建时同样处理：`backdropFilter` 退到不透明的底，`filter` 不生效，都不算错误，各记一次日志。

#### 6.4.9 成本与完成标准

- **没用到就不花钱**：节点没有这三个属性时，绘制不多做属性求值。用节点的热标志记住“有没有”，在样式重算和设置属性时更新。`bench_gallery_ui` 的界面加绘制 CPU 时间在改动前后各跑 5 次，中位数相差不超过 2 %。没有这些属性时命令流和以前完全一样。
- 稳定状态下绘制不分配内存。
- 测试：
  - Golden：两层朝外、朝内、负 `spread`、圆角、`clip = true` 的卡片、滚动区里被裁掉的阴影、毛玻璃菜单盖在文字上、灰掉的子树、滤镜里嵌滤镜、减少透明效果，深浅两套主题；1x 与 1.5x；四个后端的容差沿用现有规则。
  - 单元：设置与读回、每种错误、内存不足逐点失败、过渡（层数不同、朝向不同、种类不同、中途换目标）、超过层数、热标志在换样式、换主题、换状态以后仍然对。
  - 布局：每种写法、每种错误、`.lnvl` → `.lnvlb` → 读回一致、旧格式不变、fuzz 60 秒。
- 文档：`docs/api`、`docs/guides/03-ui-and-themes.md` 里加“菜单改成毛玻璃”和“悬停时抬起的卡片”两节、功能矩阵、`qt6.md` 与 `reference-apps.md` 的对应行、交接文件。

---

## 7. 平台窗口材质、透明交换链与无障碍（G, H, #6, #7）

### 7.1 透明交换链 GPU API（定义归 `RFC-0030`）

透明交换链扩展（`LnvGpuAlphaMode`、`LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN`、`LnvGpuSwapchainDesc` 尾部 `alpha_mode` 字段及 Windows `WS_EX_NOREDIRECTIONBITMAP` 建窗透明标志）统一在 `RFC-0030`（`docs/rfc/0030-overlay-window-and-transparent-swapchain.md`，随 PR #380 合并）定义，避免两份 RFC 重复维护；本 RFC 窗口材质直接引用 `RFC-0030`。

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

> 样式过渡和入场、退场、移动的部分以 `RFC-0046` §7 为准（2026-12-28）。

当前 `src/ui/ui_anim.c:448` 在 `lnv_anim_driver_reduced_motion(ui->anim_driver)` 为真时直接取消/跳过风格过渡（0 ms 瞬跳）。本 RFC 修订为：
- 大幅位移、缩放、视差、弹簧过冲、共享元素飞行与形状变形 → 替换为约 **150 ms 透明度淡入淡出**或直接呈现终态，禁止突兀瞬闪；
- 循环装饰动画（呼吸光、流光、shimmer）与装饰性 Lottie → 停在首帧/静态代表帧；
- 表达明确进度的指示器（进度条、加载旋钮）→ 保留动画。

### 8.2 隐式布局 FLIP、退场保留状态与共享元素（J, #8, #63）

> 控件的入场、退场、移动和同名飞过去以 `RFC-0046` 为准（2026-12-28）；快照过渡没有做。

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
- **图标符号动效（#24，Rev 2 补充）**：与 `T5-UI-08` 矢量图标配合，提供弹跳、脉冲、替换过渡（保留共享部件只过渡差异）、分层绘制顺序动效、**多色渲染模式**与**按数值控制绘制长度**（实现前核对 Apple 文档各效果最低 OS 门槛）。
- **擦除与溶解转场预设（Rev 2）**：基于快照过渡（§8.2）+ 阈值蒙版提供线性、时钟扇形、光圈、百叶窗、方块溶解、灰度图擦除与 3D 卡片翻转预设（演示文稿与视频剪辑复用）。
- **叠加式动画合成（Rev 2，低优）**：同一属性上多段动画结果相加（类似 Web Animations `composite: add`）。

### 8.5 形状变形（K, #27）

- **1.0 内置**：圆角矩形与圆（以及平滑圆角系数）之间通过插值 `LnvCornerShape` 实现零顶点开销 SDF 变形（`NULL` 视作直角）。
- **开放评估（OQ-4）**：参数化圆角多边形变形（特征点映射 + 三次贝塞尔对齐，参考算法思路不抄代码）与 1.x 任意 SVG 路径变形。

---

## 9. 取色、动图、设计令牌与外部格式模块（#9, #23, #30, #38, #44, L）

> §9.1 和 §9.2 由 `RFC-0049` 取代，接口以那里为准；§9.3 不进 1.0（`RFC-0049` §7）。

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

- **定位**：可选构建模块（`LNV_ENABLE_EXT_LOTTIE`，默认关），1.0 之后再做（2026-12-25 决定；下面写的“1.0”指它的第一版），纯 C17 编写，**输出为 Render2D 图元/图层绘制命令**（自然进入 D3D11/D3D12/Vulkan/Metal/GLES3 全后端 Golden）。
- **1.0 支持子集（Rev 2 按 airbnb 官方逐端共同基线扩大）**：形状层、Null/Solid 图层与 `parent` 变换链、矩形/椭圆/Polystar/贝塞尔路径、Repeater、纯色与线性/径向渐变填充及描边（含虚线描边与 Fill Rule）、变换关键帧、Hold 与空间贝塞尔插值、修剪路径（复用 §5.2）、路径逐点插值（复用 §2.3）、不透明度、Mask Add/Subtract/Intersect、Alpha 与反向 Alpha 轨道遮罩（顺带支持亮度遮罩）、内嵌图片（**禁止外部资源**）、Markers（按名称播放片段）、时间重映射 `tm` 与深度有限的预合成（precomp）。
- **1.0 明确不支持**：表达式、文字层、Merge Paths、AE 特效、3D 图层。解析时遇到不支持项必须返回 `LNV_ERR_UNSUPPORTED`，并填写出错层索引/名称诊断。
- **离线编译路径（Rev 2，对照 Qt `lottietoqml`）**：提供构建期工具将 Lottie JSON 编译为紧凑二进制描述，运行时可仅链接二进制播放器（不带 JSON 解析器，更小且攻击面更小，符合按需原则）；运行时 JSON 播放器作为可选开关保留。
- **安全与已知漏洞教训**：针对开源实现 `rlottie` 2026 年公开漏洞（NVD `CVE-2026-49510` 整数溢出、`CVE-2026-49509` 越界读，Ubuntu `USN-8559-1` / `USN-8559-2`），本模块强制：
  - `parent` 链与预合成 `refId` 环检测；隐藏图层仍参与 `parent` 和遮罩计算；`ind` 仅在本合成内唯一；
  - 硬上限：文件 `4 MiB`、JSON 深度 `32`、预合成递归深度 `8`、重复器实例总数 `256`、单层关键帧 `4096`、总路径点数 `65536`、画布尺寸 `4096×4096`；
  - 所有数组/字节分配一律走 `lnv_mul_overflow_size` / `lnv_add_overflow_size`；配备 `fuzz_lottie` 并纳入 CI fuzz 门禁。
- **工作量重新估算（Rev 2）**：扩展子集与离线编译器合计约 **6–9 人周**。

### 9.5 `Lunivect::Ext::Svg` 边界与矢量导出兜底（#23，Rev 2）

静态 SVG 子集导入（路径、基础形状、变换、渐变、裁剪、蒙版、透明度、描边）**建议另开独立 RFC**（复用 §2.3 路径运算），同样提供“离线编译 + 可选运行时解析”双路径；禁用脚本、禁用外部实体与外部 URI（防 XXE/SSRF）、不支持 SMIL 动画，XML 不用 `libxml2`（自研小解析器或 Expat MIT，写 ADR），配备 `fuzz_svg` 与资源上限。**导出到 PDF/SVG 时的效果处理**：背景模糊、角度渐变、复杂混合等 GPU 效果导出矢量文件时按区域栅格化兜底（实现归将来 `Ext::Pdf`）。

---

## 10. 性能预算、移动端降级策略与 Golden 验证

### 10.1 设计性能预算（目标值，实测数据待基准工具产出）

> **说明**：下表是 2026-12-21 定的**设计目标**，不是实测。手机、平板和 iPad 的实测在它下面。

| 场景 | 参考桌面 1080p 目标 | Adreno 650 平板目标 | 降级开关 |
| :--- | :--- | :--- | :--- |
| 单层 σ=12 dual-Kawase 模糊 | ≤ 0.6 ms | ≤ 1.8 ms | 降采样起始倍率 0.5× → 0.25× |
| 8 个背景模糊区域（分组后，1080p 60 FPS） | ≤ 3.5 ms 总计 | ≤ 7.0 ms 总计 | 超过预算档自动降为低采样 / 关噪点 |
| 液态玻璃（单导航条） | ≤ 1.2 ms | ≤ 2.8 ms | 低端关闭色散（3→1 采样）与折返 |
| 辉光（全屏图层，半径 24） | ≤ 1.0 ms | ≤ 2.2 ms | 减小半径（每减半少一级） |
| 稳态静态背景复用 | ≤ 0.1 ms（跳过重算） | ≤ 0.2 ms | 脏区哈希未变则零重绘 |

**移动设备的实测**（2026-12-31，`bench-render2d-filters`，Release，画到 1920×1080 的纹理，60 帧取中位数）。显卡时间，毫秒；括号里是比同样的画面不加效果多出来的。通道数不含主通道：

| 场景 | 通道 | 平板 Adreno 650，GLES 3 | 手机 Adreno 750，Vulkan | iPad M4，Metal |
| :--- | ---: | ---: | ---: | ---: |
| 全屏一层，不加效果 | 0 | 6.48 | 3.59 | 1.14 |
| 全屏模糊 σ=3 | 2 | 11.07（+4.59） | 9.03（+5.45） | 1.29（+0.15） |
| 全屏模糊 σ=12 | 3 | 5.52（−0.96） | 4.11（+0.52） | 0.69（−0.45） |
| 全屏模糊 σ=24 | 4 | 5.19（−1.29） | 3.89（+0.30） | 0.68（−0.46） |
| 全屏模糊 σ=64 | 4 | 4.59（−1.89） | 3.83（+0.24） | 0.68（−0.47） |
| 24 张卡片，各一个投影滤镜 σ=8 | 96 | 10.28（+6.35） | 7.14（+4.32） | 5.75（+4.74） |
| 24 张卡片，各一个投影滤镜 σ=24 | 120 | 12.81（+8.88） | 7.82（+5.00） | 7.01（+6.00） |
| 顶上一条毛玻璃 | 7 | 4.04（+1.08） | 2.60（+0.74） | 0.51（+0.26） |
| 8 块毛玻璃 | 48 | 7.24（+4.27） | 4.64（+2.78） | 2.16（+1.91） |
| 一条液态玻璃 | 3 | 3.79（+0.83） | 2.44（+0.58） | 0.31（+0.05） |
| 8 块液态玻璃，各自一组 | 24 | 6.19（+3.22） | 4.41（+2.55） | 1.11（+0.86） |
| 8 块液态玻璃，连成一组 | 3 | 15.99（+13.02） | 9.31（+7.45） | 1.12（+0.86） |
| 全屏辉光，半径 24 | 8 | 15.62（+9.14） | 8.66（+5.07） | 1.23（+0.09） |

- 对着上面平板那一列的目标：模糊、8 块背景模糊、一条液态玻璃达到了；**辉光没有达到**（目标 2.2，实测多 9.1），而且减小半径没有用，半径 8 也要多 9.0：所以贵的不是随半径增加的那几级，减小半径这个“降级开关”在手机上不起作用。记在 `TD-037`。
- 模糊半径大的反而便宜：图层从一半或四分之一的尺寸开始画。σ=3 要全尺寸做，是手机上最贵的一档。要一点点虚化时用 6 以上。
- 几块玻璃分开放时，各自一组比连成一组便宜得多：连成一组要在包住全部的那个大方框里，对每个像素算 8 个形状。`glassMerge` 只在它们真的会连起来时用。
- 投影滤镜按张数收钱。圆角矩形的阴影用 `boxShadow`，它不要通道，200 个也只是一个批次。
- 处理器的时间没有写在表里：Vulkan 在 Adreno 上每个通道约 0.16 毫秒（KI-302），24 张卡片 96 个通道就是 16 毫秒。怎么省见 `docs/decisions/2026-12-31-passes-together.md`。
- 设备不同，后端也不同，三列之间不能直接比显卡。手机和平板的频率会自己变：平板上“全屏一层，不加效果”一次是 6.48，另一次是 4.97。所以平板那一列里一两毫秒的差别不说明什么。

### 10.2 全后端 Golden 与实机验证硬要求

- 每类新增效果均须覆盖 **D3D11、D3D12、Vulkan、Metal、GLES3** 五后端及多 DPI（100% / 125% / 200%）Golden 参考图（Metal 取自 macOS CI 制品，GLES3 在 Adreno 650 平板上实测）。有简单参考实现的效果（图层滤镜 `T6-FX-03`、背景滤镜 `T6-FX-05` 第 1 部分）改用浮点参考逐像素比较，见 `DECISIONS.md` 2026-12-22；
- 必测专项回归：设备丢失/交换链重建后的缓存纹理清空与恢复、背景滤镜 Backdrop Root 隔离、重叠双玻璃、Windows 透明窗口拖动缩放无闪烁、Android 12+ 跨窗口模糊动态开关、减少透明/减少动画开关切换。
- 必配 fuzz 目标：`fuzz_cube_lut`、`fuzz_lottie`、`fuzz_design_tokens`、`fuzz_gif`、`fuzz_apng`、`fuzz_anim_webp`、`fuzz_svg`（对应模块 PR 中接入 CI）。

---

## 11. 开放问题定案（2026-12-21，Claude）

- **OQ-1（已定案：方案 A，依赖分段）**：没有背景滤镜、也没有读目标混合模式的帧，GPU 命令流与改动前完全一致；须用 Golden 加基准证明零回归。
- **OQ-2（已定案：初值 + 方案 A）**：参数按草稿初值实现，Golden 与人工验收后微调；多玻璃融合进 **1.0**（同容器最多 8 块，复用粘液融合数学核）。
- **OQ-3（已定案：方案 A，定义移至 `RFC-0030`）**：`LnvGpuSwapchainDesc` 尾部追加 `alpha_mode` 并加能力位；**唯一权威定义归 `RFC-0030`**（含 Windows `WS_EX_NOREDIRECTIONBITMAP` 建窗透明标志），本 RFC §7.1 仅引用。
- **OQ-4（已定案：方案 A）**：参数化圆角多边形变形进 **1.0**，排在效果任务最后。
- **OQ-5（已定案）**：
  - `#25` 广色域与 HDR：另开**色彩管理 RFC**（`T6-RFC-04`，ICC、Display P3、HDR 输出、主题与画布色彩空间），目标 **1.0**；本 RFC 保留浮点强度不截断，不堵路。
  - `#26` Rive：`1.x`。
  - `#27` 任意 SVG 路径变形：`1.x`。
  - `#69` 散景与景深模糊：进 **1.0**（内置效果库滤镜，低优先级）。
  - `#70` 动画状态机：进 **1.0**（排在 §8 过渡之后，精确 API 届时单独定稿）。2026-12-29：设计在 `RFC-0058`（草案）。
- **OQ-6（已定案）**：
  - `#47` 渲染线程：本 RFC 选**方案 B**（动画求值数据结构按可交给渲染线程的不可变快照设计）；另开**渲染线程 RFC**（`T6-RFC-05`，目标 **1.0**），先在 Windows D3D11 和 Adreno 650 GLES3 做原型测收益与风险再定是否启用，**原型必须覆盖“渲染线程动画 + 逐帧回调混用”刷新率减半风险**。2026-12-29：改成先量再定要不要原型；量的结果是 1.0 不做，见 `RFC-0057`。
  - `#48` 可视化效果编辑器：`1.x`。
- **OQ-7（已定案：全方案 A）**：动图归 `Lunivect::Image`，路径运算归 `Lunivect::Core`，吸顶归 `Lunivect::UI`。
- **OQ-8（已定案，含按需开关与先定稿精确 API 流程）**：
  - 新增 `T6-RFC-04`（色彩管理 RFC，1.0）与 `T6-RFC-05`（渲染线程 RFC，1.0 原型先行）。
  - 每个 `T6-FX-*` 任务的首个 PR 必须是纯文档 PR，修订本 RFC 补充精确 C 声明并获批后再写实现（见 §1.3）。
  - 既有子任务（`T6-FX-01`–`T6-FX-12`）：
    - `T6-FX-01`：Core 平滑圆角、Oklab/OKLCH 色彩 API 与渐变色空间（#10, #51；HCT 按公开算法自研）
    - `T6-FX-02`：Core 路径运算 `path_ops.h`（#57）
    - `T6-FX-03`：Render2D 图层滤镜链、阴影/发光缓存、颜色矩阵/色调、Photoshop 样式、复合蒙版与 3D LUT + `fuzz_cube_lut`（#1, #14, #34–#37, #40, #49, #50, #53, #55, #56）
    - `T6-FX-04`（2026-12-24 拆成两项：`T6-FX-04a` 辉光，`T6-FX-04b` 其余）：Render2D 辉光 Bloom、帧反馈、网格扭曲、UI 子树离屏纹理源（§3.7，按 `max_texture_2d` + 总显存预算）、自定义滤镜模式与内置效果/光效预设（含 #69 低优散景/景深）+ GLES3 接线（#4, #31–#33, #41, #42, #54, #65, #69）
    - `T6-FX-05`：Render2D 背景滤镜、Backdrop Root、液态玻璃（含多玻璃融合）与全后端设备丢失恢复（#2, #3, OQ-1/OQ-2）
    - `T6-FX-06`：完整混合模式/Porter-Duff、描边增强、网格/菱形/图案填充与渐隐边缘蒙版（#11–#13, #15, #39, #52, #58）
    - `T6-FX-07`：文字装饰扩展、文字效果与逐字形动画（#16, #59, #60）
    - `T6-FX-08`：2D 透视/3D 图层、`Render3D` 嵌入视图、2D 粒子与粒子文字（#17, #19, #43, #61, #62）
    - `T6-FX-09`：引用 `RFC-0030` 透明交换链落地 `Platform` 窗口材质与 `LnvSystemPrefs.reduced_transparency`（#6, #7）
    - `T6-FX-10`：UI 效果属性、Layout 语法、双光源海拔阴影主题、吸顶、动效/过渡/减少动画修订、动画状态机（#70）与参数化圆角多边形变形（OQ-4，排效果最后）（#5, #8, #18, #20–#22, #24, #45, #46, #63, #64, #66–#68, #70）
    - `T6-FX-11`：图片动态取色、设计令牌导入 CLI 与动图增量解码（#30, #38, #44）
    - `T6-FX-12`：`Lunivect::Ext::Lottie` 纯 C17 子集模块、`fuzz_lottie` 与全后端 Golden（#9；#23 SVG 另开 RFC）

---

## 12. 参考出处

- Wayland `ext-background-effect-v1` 协议：`https://wayland.app/protocols/ext-background-effect-v1`
- Windows 11 `DWMWA_SYSTEMBACKDROP_TYPE`（= 38）：`https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwmwindowattribute`
- Android 12+（API 31）窗口模糊与监听器：`https://developer.android.com/reference/android/view/WindowManager#addCrossWindowBlurEnabledListener`
- Apple 文档：`NSWorkspace.accessibilityDisplayShouldReduceTransparency`、`UIAccessibility.isReduceTransparencyEnabled`、`NSVisualEffectView`、`CAMetalLayer.isOpaque`、`NSGlassEffectView`（macOS 26.0+）
- W3C Filter Effects Level 2（Backdrop Root 定义）：`https://drafts.fxtf.org/filter-effects-2/`
- `rlottie` 2026 漏洞参考（本轮已检索 NVD/Ubuntu）：`CVE-2026-49510`（NVD 整数溢出）、`CVE-2026-49509`（NVD 越界读）、Ubuntu `USN-8559-1` / `USN-8559-2`
- Jimenez（SIGGRAPH 2014）*Next Generation Post Processing in Call of Duty: Advanced Warfare*
- 设计令牌格式：W3C Design Tokens Format（DTCG）
