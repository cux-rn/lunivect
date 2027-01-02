# RFC-0054：看得清字的玻璃、放大镜、玻璃控件和窗口材质

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-05` 剩下的（自适应着色、背景放大镜）、`T6-FX-10` 剩下的（玻璃控件）、`T6-FX-09`（窗口材质）
- 模块：`Lunivect::Render2D`（两种效果）、`Lunivect::UI`（一个控件、主题令牌）、`Lunivect::Platform` 与 `Lunivect::App`（窗口材质）
- 取代：`RFC-0029` §4.3 的“留到后面”、§7.2

## 1. 做什么

| 例子 | 用什么 |
|---|---|
| 毛玻璃或液态玻璃上面的字，不管背后是什么都看得清 | 效果 `lnv_effect_legible` |
| 选文字、取颜色时手指上方的放大镜 | 效果 `lnv_effect_magnify` |
| 悬浮的工具栏、标签栏、按钮，靠近时像水滴一样连起来 | 控件 `GlassView` |
| 整个窗口透出桌面：Windows 的 Mica 和 Acrylic，macOS 的半透明侧栏 | 窗口的 `material` |

不做：静态背景的复用（背景没变就不重画模糊）：现在一块面板 0.1 毫秒量级，先量过再说。浅色和深色之间自动翻转文字颜色：iOS 那样要把画面读回来，晚几帧，而且会闪；下面的做法保证对比度，不翻转。

## 2. 两种效果（`render2d_effects.h`，叫到才链接）

```c
/** Moves every pixel towards `ground` as far as text of the colour `text` needs to have a contrast of `ratio` to it, and no further.
 *  Behind a blur, for glass that carries text. `ratio` 1..21, 4.5 for text and 3 for icons (WCAG); 1 changes nothing. */
LNV_API LnvFilterOp lnv_effect_legible(LnvColor8 text, LnvColor8 ground, float ratio);

/** A circle around `center` that shows what is around `place` `zoom` times as large, with a rim that bends as a lens does. */
LNV_API LnvFilterOp lnv_effect_magnify(LnvVec2 place, LnvVec2 center, float radius, float zoom);
```

1. **`legible`**：对每个像素（已经模糊过，所以是平滑的）求最小的 `a`，使 `mix(像素, ground, a)` 与 `text` 的 WCAG 对比度达到 `ratio`。混合在 sRGB 里做，和着色一样；亮度在线性空间算；在 0..1 上二分 5 次，最后一段按直线插值，不然平滑的背景上看得见 1/32 一级的台阶。`ground` 自己都不够的时候给 1。只往 `ground` 那一侧移，旁边的像素不会一个变亮一个变暗。
2. 背后本来就够暗（或够亮）的地方不动，所以玻璃仍然透；只有真的看不清的地方才变浓。这就是它比固定着色好的地方。
3. **`magnify`**：`place` 和 `center` 分开，因为手指下面的字要显示在手指上方。放大的是已经画好的像素，2 倍以内清楚，更大的用 `MirrorView`。外圈的四分之一回到原来的大小，像厚的透镜；那里每个像素沿半径多采 3 次。
4. 和别的效果一样：参数夹到合法值，过渡逐个数插值；`legible` 的 `ratio` 从 1 起（到 2 为止逐渐生效），`magnify` 在 `zoom` 为 1、`place` 就是 `center` 时，都是“什么也不变”。

## 3. `GlassView`（控件 57，单独登记）

一块液态玻璃，孩子画在上面，排法和 `Stack` 一样。

| 属性 | 编号 | 类型 | 默认 | 说明 |
|---|---|---|---|---|
| `glassGroup` | 226 | Bool | false | 自己不是玻璃，而是把里面的 `GlassView`（隔几层都行）当成一块来画 |
| `glassMerge` | 227 | Float，可以动画 | 0 | DIP：`glassGroup` 里比这近的两块连起来 |
| `glassStyle` | 228 | Enum | `regular` | `clear` 更透，给照片和视频上面的按钮用 |
| `glassPointerLight` | 229 | Bool | false | 鼠标在上面时高光朝着它转，离开时慢慢转回去 |

```c
/** All numbers of the glass; `shapes`, `shape_count`, `light` and `filters` are ignored. NULL: those of the theme again. */
LNV_API LnvResult lnv_glass_view_set_glass(LnvUi *ui, LnvNode node, const LnvCanvasGlass *glass);
```

1. **着色**是 `background`（纯色；没有写时用主题令牌 `color.glass.regular` 或 `color.glass.clear`；内置主题里没有这两个，那时按文字的颜色选半透明的黑或白，不用玻璃的程序就不多带东西）。**看得清**：滤镜是主题令牌 `material.glass`（没有时模糊 σ 6、饱和度 1.3），后面自动接一个 `lnv_effect_legible(foreground, 着色去掉透明, 4.5)`（着色自己和文字的对比度不够时用黑或白）；`clear` 用 3。应用不想要就写自己的 `backdropFilter`，那时照写的来，不再加。
2. **小的玻璃**：斜面和深度不超过短边的四分之一，所以 28 高的按钮也不会整个都是弯的。
3. **`glassGroup`**：里面的 `GlassView` 自己不画，由最近的、开着 `glassGroup` 的那个一次画完，这样它们互相看不见、靠近了会连起来。排成一行就在里面放 `Row`，它自己没有排法。着色不同的分开画，不会连；一次最多 8 块，多的分几次。画在组里所有别的东西下面，所以组里只放玻璃和玻璃上面的内容。中间空的地方点击穿过去。
   - 玻璃跟着孩子的位置动画和 `transform` 的缩放走。渐显和渐隐的孩子自己画自己的（一次画完的几块只能有一个透明度），播完再连上。
   - 中间隔着会裁剪的容器（`ScrollView`、`clip`）、`filter`、`TiltView`，或者转了角度的，自己画自己的，不连。
4. **减少透明效果**、`LNV_RENDER2D_FILTERS=OFF`、高对比度主题：不画玻璃，画不透明的 `color.surface` 加 1 DIP 的边框，和 `backdropFilter` 一样。
5. 按下时变大、弹回来用样式里的 `transform` 过渡，指南里给一个例子，不做成属性。
6. 光的方向是整块共用的；`glassPointerLight` 停下来以后不要帧，减少动画时不动。

指南写清楚什么时候用：悬浮的导航层；不给列表的每一行，也不要一层叠一层。

## 4. 窗口材质

```c
/* What the ground of a window is made of, by what the window is for; the system decides how it looks. */
typedef uint32_t LnvWindowMaterial;
#define LNV_WINDOW_MATERIAL_NONE      0u
#define LNV_WINDOW_MATERIAL_MAIN      1u   /* a main window: Mica */
#define LNV_WINDOW_MATERIAL_TABBED    2u   /* one with tabs in its title bar: Mica Alt */
#define LNV_WINDOW_MATERIAL_TRANSIENT 3u   /* a panel that comes and goes: Acrylic */

LNV_API LnvResult lnv_platform_window_set_material(LnvPlatform *platform, LnvPlatformWindow *window, LnvWindowMaterial material, bool dark);

/* lnv_app */
LNV_API LnvResult lnv_window_set_material(LnvWindow *window, LnvWindowMaterial material);
LNV_API LnvWindowMaterial lnv_window_material(const LnvWindow *window);

/* The background that the theme gives to the root is not drawn: the window has a ground of its own. */
LNV_API LnvResult lnv_ui_set_window_ground(LnvUi *ui, bool has_ground);
LNV_API bool lnv_ui_window_ground(const LnvUi *ui);
```

- `LnvPlatformCapsEx` 末尾加 `uint32_t window_materials`：能用的几种，按位（`1u << LNV_WINDOW_MATERIAL_…`）。
- `LnvWindowDesc` 末尾加 `LnvWindowMaterial material`。`lnv_app` 看能力位：能用就建透明的窗口、设材质、不画主题的窗口底色；不能用就是普通窗口，**不算错误**。应用在半透明的面板上画自己的颜色就行。
- 用原来的 `MICA`、`ACRYLIC` 命名的草稿不用了：同一个名字在别的系统上没有意义。

| 系统 | 怎么做 | 这一批 |
|---|---|---|
| Windows 11 22621 起 | `DWMWA_SYSTEMBACKDROP_TYPE` 2、4、3，`DwmExtendFrameIntoClientArea` 整个窗口，深浅跟着主题（`DWMWA_USE_IMMERSIVE_DARK_MODE`） | 做 |
| Windows 10、更早的 11、Vulkan 后端 | 报告不能用 | 做 |
| macOS | `NSVisualEffectView` 垫在内容下面：`MAIN` 是 `UnderWindowBackground`，`TABBED` 是 `Titlebar`，`TRANSIENT` 是 `Popover`；系统有 `NSGlassEffectView`（macOS 26）时 `TRANSIENT` 用它，运行时找，旧的 SDK 也能编。深浅跟着 `dark` 参数 | 做（2027-01-01） |
| Linux | **1.0 不做**：能力位为 0，调用返回 `LNV_ERR_UNSUPPORTED`，退回程序内模糊（`ext-background-effect-v1` / `org_kde_kwin_blur` 放 1.x） | 不做 |
| Android、iOS | 主窗口没有意义 | 不做 |

1. 透明效果被用户关掉、省电、远程桌面、窗口失去焦点时，系统自己换成纯色，不用管。`LnvSystemPrefs.reduced_transparency` 时 `lnv_app` 仍然用材质：系统给的就是纯色。
2. 高对比度主题时设成 `NONE`，并画不透明的底色。
3. 材质要透明的窗口，建好以后不能把普通窗口改成有材质的：返回 `LNV_ERR_PRECONDITION`。几种材质之间可以随时换。
4. 自己画标题栏（`custom chrome`）的窗口也行；圆角和阴影仍然由系统画。
5. 拖动大小时不能闪黑、不能露出桌面：用 `tests/manual/win32_drag_resize.cpp` 量。

**定案时不同的地方**（2026-12-29）

- `lnv_platform_window_set_material` 多一个参数 `dark`。材质和标题栏的深浅是一回事，平台层不知道应用用的是深色还是浅色主题；跟着系统会在“系统浅色、应用深色”时让白字压在浅色材质上。系统切换深浅时，平台层会把它改回应用说的那一种。
- 加了 `lnv_window_set_material`（`lnv_app` 每次换主题都会重设材质，应用绕过它去换会被改回来）和 `lnv_window_material`（自己写 `callbacks.frame` 的应用要知道该不该用透明清屏）。
- 加了 `lnv_ui_set_window_ground`：底色是主题给根控件的，不画它要在界面里做。只管主题给的；应用自己写在根控件上的照画。
- 窗口描述的名字是 `LnvWindowDesc`，草稿写错了。
- 自己画标题栏的窗口只把边框往里扩 1 个像素（底边），不是整个窗口：整个窗口扩进去时，系统会把它自己的三个按钮画在应用的按钮下面，隔着透明的地方看得见。材质本来就铺满整个窗口（`DWM_SYSTEMBACKDROP_TYPE` 的说明，<https://learn.microsoft.com/windows/win32/api/dwmapi/ne-dwmapi-dwm_systembackdrop_type>），Windows 终端也是这样做的（`NonClientIslandWindow::_UpdateFrameMargins`）。
- 自己画标题栏的透明窗口原来是没有边框的 `WS_POPUP`，没有阴影和圆角。第一次设材质时换成普通窗口的样式，以后不换回去。

**macOS**（2027-01-01，GitHub 的 macOS 26 虚拟机；像素读回来看过）

| 材质 | 浅色：蓝底上 / 白底上 | 深色：蓝底上 / 白底上 |
|---|---|---|
| `MAIN` | (197,197,222) / 222 的灰 | (34,34,79) / 79 的灰 |
| `TABBED` | (192,192,241) / 241 的灰 | (46,46,94) / 94 的灰 |
| `TRANSIENT`（玻璃） | (174,174,255) / (245,245,255) | (21,21,191) / (90,90,97) |

- 窗口失去焦点时 `NSVisualEffectView` 自己换成一种灰；“减少透明度”打开时每种材质都是单一的颜色。都是系统做的，和 Windows 一样不用管。
- 有材质时标题栏设成透明的，材质才铺到它下面。
- macOS 26 以前的系统上没有测试；那里 `TRANSIENT` 走 `Popover`。

## 5. 体积和速度

| 量什么 | 目标 |
|---|---|
| 不用这些的程序 | 多 0.5 KB 以内 |
| `GlassView`，不算 `lnv_canvas_draw_glass` 自己的 | 5 KB 以内 |
| 窗口材质 | 1.5 KB 以内 |
| `legible` 在一块 400 × 60 的工具栏上 | 0.01 毫秒以内（RTX 4070 Laptop） |

`GlassView` 做完以后（MSVC x64，Release）：目标文件里 10.0 KB 代码，加上表和异常信息一共 11.8 KB，是目标的两倍多。多出来的是分组（两边都要问同一套“画在原处吗”）和光的转动。窗口材质的两个新文件一共 2.4 KB（代码和常量 1.6 KB，其余是异常信息），比目标多，多在错误文字和给测试换掉系统调用的那一层。`legible` 单独没有量；整条 800 × 72 的工具条，连模糊、`legible` 和玻璃一共 0.028 毫秒（`bench-ui-glass`，D3D11）。

## 6. 测试

- `legible`：随机的像素、字色、底色、比例：结果的对比度不低于 `ratio - 0.05`（底色够时），`a` 不比慢算法求出来的大 1/32 以上；够的地方一个字节都不变。
- `magnify`：`zoom` 1 时原样；中心不动；和公式对照；圆外不变。
- `GlassView`：随机的孩子（位置、藏起来、圆角、多于 8 个）和自己拼的 `lnv_canvas_draw_glass` 逐像素一样；点击穿过空隙；减少透明效果；停下以后不要帧；派生类；照片和纯黑纯白上面的字，对比度量出来都够。
- 窗口材质：能力位、每种错误、换材质、深浅切换；看得见的样子由负责人看演示程序。
- 参考图：一条悬浮工具栏、三个连起来的按钮、一个放大镜，压在照片上，深浅各一张，五个后端。
