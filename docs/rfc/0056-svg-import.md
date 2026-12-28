# RFC-0056：SVG 导入：图标和插图

- 状态：Accepted（架构师授权，2026-12-29）；写代码前还没有动任何接口
- 任务：`T6-PAR-11`
- 模块：`Lunivect::Render2D`（可绘制数据和播放）、`Lunivect::Ext::Svg`（解析，可选）、`Lunivect::UI`（图标的新种类）、`tools/svgc`（离线编译）
- 依赖：`ADR-0023`（XML 自己解析）、`RFC-0029`（画布的形状、虚线、混合层）、`RFC-0052`（亮度变不透明度）
- 兑现：`RFC-0029` §9.5

## 1. 做什么

| 例子 | 用什么 |
|---|---|
| 图标库（Lucide、Material、Feather、Fluent、自己画的）里的 `.svg` 当界面图标，颜色跟着文字 | `svgc` 编进程序，`lnv_ui_icon_register` 起名字，到处用这个名字 |
| 空状态的插图、启动画面、品牌标志，有渐变和裁剪，任意大小都清楚 | `svgc` 编进程序，`lnv_render2d_image_from_drawing`，放进 `Image` |
| 用户或网络给的 `.svg` | `lnv_svg_load`，其余一样 |
| 在画布上画 | `lnv_canvas_draw_drawing` |

三件东西分开，各自按需：

```
.svg ──解析（Ext::Svg，运行时或 svgc 里）──→ 可绘制数据（LNVD，一段字节） ──播放（Render2D）──→ 画布
```

- 可绘制数据是紧凑的绘制命令，不是位图，也不是对象树。画的时候走画布已有的填充、描边、裁剪、图层，所以随便放大、旋转、过渡都清楚。
- 用 `svgc` 的程序只带播放的代码（4 KB 以内），不带解析器；连播放用到的虚线、椭圆渐变、蒙版也只在图里真的有时才链接。

## 2. 可绘制数据和播放（`include/lunivect/drawing.h`）

```c
/** Something to draw that does not change: made by lnv_svg_load or by tools/svgc. Immutable, counted; any thread may hold it. */
typedef struct LnvDrawing LnvDrawing;

/** Code that only some drawings need. Name those that `data` needs and no others are linked; svgc writes them down by itself. */
typedef struct LnvDrawingPart LnvDrawingPart;
LNV_API const LnvDrawingPart *lnv_drawing_part_shapes(void);  /* dashes, elliptical radial gradients, gradients along strokes */
LNV_API const LnvDrawingPart *lnv_drawing_part_masks(void);   /* masks */

typedef struct LnvDrawingDesc {
    uint32_t size;                        /* = sizeof(LnvDrawingDesc) */
    const void *data;                     /* LNVD, aligned to 4 bytes */
    size_t data_size;
    bool borrow;                          /* `data` outlives the drawing, as data in the program does: no copy */
    const LnvDrawingPart *const *parts;   /* borrowed for the call */
    uint32_t part_count;                  /* 0..8 */
} LnvDrawingDesc;
LNV_INLINE LnvDrawingDesc lnv_drawing_desc_default(void);

/** Checks all of `data`, so it may come from a file.
 *  LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (broken; the message tells where), LNV_ERR_UNSUPPORTED (newer version, or a part
 *  is missing; the message names it), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY. */
LNV_API LnvResult lnv_drawing_create(LnvContext *ctx, const LnvDrawingDesc *desc, LnvDrawing **out_drawing);
LNV_API void lnv_drawing_retain(LnvDrawing *drawing);     /* any thread */
LNV_API void lnv_drawing_release(LnvDrawing *drawing);    /* any thread; accepts NULL */

LNV_API LnvVec2 lnv_drawing_size(const LnvDrawing *drawing);              /* natural size in DIP */
LNV_API bool lnv_drawing_uses_current_color(const LnvDrawing *drawing);

typedef uint32_t LnvDrawingFlags;
#define LNV_DRAWING_RECOLOR 0x1u          /* everything in `current`; only its opacity is that of the drawing. For icons in black */

typedef struct LnvDrawingDrawDesc {
    uint32_t size;                        /* = sizeof(LnvDrawingDrawDesc) */
    LnvColor8 current;                    /* what currentColor is; default black */
    LnvColor8 tint;                       /* multiplies every colour, as the tint of an image does; default white */
    LnvDrawingFlags flags;
} LnvDrawingDrawDesc;
LNV_INLINE LnvDrawingDrawDesc lnv_drawing_draw_desc_default(void);

/** Draws it over `dst`, stretched if `dst` has other proportions than lnv_drawing_size. `desc` NULL: defaults. */
LNV_API void lnv_canvas_draw_drawing(LnvCanvas *canvas, const LnvDrawing *drawing, LnvRect dst, const LnvDrawingDrawDesc *desc);

/** An image whose content is a drawing: everything that takes an image to draw it whole takes this one. Holds the drawing. */
LNV_API LnvResult lnv_render2d_image_from_drawing(LnvRender2D *render2d, LnvDrawing *drawing, LnvRender2DImage *out_image);
```

### 2.1 画成什么样

1. `dst` 宽或高不大于 0、变换不可逆：什么都不画。
2. 播放时先关掉像素对齐（`lnv_canvas_push_snapping(false)`）：图里的矩形对齐了、旁边的曲线没有，两者之间会裂开。
3. 画布上原有的变换、裁剪、不透明度、图层照常起作用。播放最多用 32 层栈、6 层图层（画布一共 64 和 8；数据里自己最多套 30 层，另外两层是关掉对齐和缩放）。要多少在创建时就算好了：画之前先看剩下的够不够，不够就记录 `LNV_ERR_LIMIT_EXCEEDED`，这张图一点也不画，后面的照画。
4. `tint` 乘在每个颜色上，包括渐变的每一段。`current` 自己的不透明度也乘。蒙版里面的颜色不是给人看的，是用来算透明度的：`tint` 和 `RECOLOR` 不碰它们。
5. 画布开着像素对齐、变换只有平移和正的缩放时，`dst` 的左上角先取到整像素（大小不变），然后才关掉对齐。16 像素的描边图标里，2 像素的线要正好落在格子上才清楚；图标在居中时左上角常常落在半个像素上。

### 2.2 当图片用

图片表里只记 `LnvDrawing` 的指针；怎么画、怎么放掉，是 `lnv_drawing_create` 填在它里面的函数指针。图标也这样叫。所以能收图片和图标的程序，只要没有做过一张图，就不多链接一个函数（`render2d.unused_styles`、`ui.unused_styles` 守住）。

- `lnv_render2d_image_size` 给自然大小，四舍五入，至少 1。
- `lnv_canvas_draw_image`：`dst` 是全图；给了 `src` 时按比例换算，用矩形裁剪露出那一部分。`tint` 就是上面的 `tint`；`currentColor` 是画布的“当前颜色”，默认黑（§6.2）。采样方式不起作用。
- `lnv_canvas_draw_texture`、九宫格、图案、网格、粒子、自定义着色器要的是像素：记录 `LNV_ERR_UNSUPPORTED`，文字里说明。
- `lnv_render2d_image_update`：`LNV_ERR_UNSUPPORTED`。销毁和普通图片一样。设备丢失后不用重建。

### 2.3 格式（LNVD 第 1 版）

小端，四字节对齐，读的时候不复制、不解压：点和渐变段就是 `LnvVec2`、`LnvGradientStop` 的内存样子，直接交给画布。

| 偏移 | 类型 | 内容 |
|---|---|---|
| 0 | `u32` | `0x44564E4C`（`LNVD`） |
| 4 | `u16` | 版本，1 |
| 6 | `u16` | 要哪些部分：第 0 位 `shapes`，第 1 位 `masks`；其余必须是 0 |
| 8 | `u32` | 总字节数，4 的倍数，等于 `data_size` |
| 12、16 | `f32` | 自然宽、高，0.001 到 1048576 |
| 20 | `u32` | 第 0 位：用到 `currentColor` |
| 24–40 | `u32` × 5 | 命令的字数、点数、动词数、渐变段数、虚线数 |
| 44–60 | `u32` × 5 | 保留，0 |
| 64 | | 点（8 字节）、渐变段（8 字节）、虚线（`f32`）、命令（`u32`）、动词（1 字节，末尾补 0） |

坐标都在自然大小的框里，左上角是 (0, 0)；`viewBox` 和 `preserveAspectRatio` 在解析时已经算进去了。

命令的第一个字是 `编号 | 字数 << 8`。路径用四个字表示：第一个动词、动词数、第一个点、点数；几个命令可以指同一段，`<use>` 就是这样省地方的。

| 编号 | 命令 | 后面的字 | 画布上 |
|---|---|---|---|
| 1 | 变换 | 6 个 `f32` | `push_transform` |
| 2 | 裁成矩形 | x y w h | `push_clip_rect` |
| 3 | 裁成路径 | 路径、规则 | `push_clip_path` |
| 4 | 半透明的一层 | x y w h、不透明度 | `push_layer` |
| 5 | 要蒙版的一层 | x y w h | `push_layer` |
| 6 | 从这里起是蒙版 | 1 = 按亮度 | `push_blend_layer(DST_IN)`，按亮度时加 `lnv_effect_luminance_to_alpha()` |
| 7 | 弹出 | — | `pop`（5 和 6 一起弹） |
| 8 | 填路径 | 路径、规则、画笔 | `fill_path`，拉伸过的径向渐变用 `fill_shape` |
| 9 | 描路径 | 路径、宽、端点和接头、尖角上限、画笔 | `stroke_path`，拉伸过的径向渐变用 `stroke_shape` |
| 10 | 描虚线 | 同 9，加第一段、段数、起点 | `stroke_shape` |
| 11 | 填圆角矩形 | x y w h、四个半径、画笔 | `fill_rounded_rect` |
| 12 | 填椭圆 | x y w h、画笔 | `fill_ellipse` |

画笔：`0` 颜色（一个字的 RGBA）；`1` `currentColor`（一个字，低字节是不透明度）；`2` 直线渐变（第一段、段数和延伸方式、哪几段是 `currentColor`、两个点）；`3` 径向渐变（同样，圆心、半径、6 个数的变换）。

矩形和椭圆单独有命令，是因为画布用距离场画它们，边缘更准、也不用三角化。

4 和 5 的 x y w h 是里面的东西的包围盒（含描边），解析器算好：没有它，每一层都要一张和窗口一样大的纹理。

第一个字里的字数含它自己，必须正好是这条命令（连画笔）应有的长度，所以游标总在前进。

`lnv_drawing_create` 检查：每个数是有限的；每段路径在表里，而且动词要的点数正好等于给的点数（`lnv_path_validate`）；渐变段 2 到 16 个、偏移递增；虚线 1 到 64 个、不小于 0、和大于 0；进出配对，深度在 §2.1 的上限里；命令总字数、点数不超过 §5 的上限，几个命令指同一段路径时每次都算；`needs` 和真正用到的一致。检查过以后播放不再检查。

以后加命令就升版本；旧程序读新版本返回 `LNV_ERR_UNSUPPORTED`。版本 1 的数据一直能读。

## 3. 解析（`include/lunivect/ext/svg.h`）

```c
typedef struct LnvSvgLimits {
    uint32_t max_bytes;                   /* 0 = 4 MiB */
    uint32_t max_elements;                /* 0 = 16384 */
    uint32_t max_drawn;                   /* 0 = 65536: shapes after <use> has been followed */
    uint32_t max_points;                  /* 0 = 262144 */
} LnvSvgLimits;                           /* more than four times a default counts as four times */

typedef uint32_t LnvSvgFlags;
#define LNV_SVG_STRICT 0x1u               /* whatever would be left out is LNV_ERR_UNSUPPORTED instead */

/* What was left out or is not exact: bits of LnvSvgReport::left_out */
#define LNV_SVG_LEFT_TEXT       0x001u    /* <text> */
#define LNV_SVG_LEFT_FILTER     0x002u    /* filter: drawn without it */
#define LNV_SVG_LEFT_IMAGE      0x004u    /* <image>, <foreignObject>, <video> */
#define LNV_SVG_LEFT_EXTERNAL   0x008u    /* a reference to something outside of the file */
#define LNV_SVG_LEFT_ANIMATION  0x010u    /* <animate> ...: drawn as if it were not there */
#define LNV_SVG_LEFT_SCRIPT     0x020u    /* <script>, on... attributes */
#define LNV_SVG_LEFT_PATTERN    0x040u    /* <pattern> as a paint: its fallback colour, or nothing */
#define LNV_SVG_LEFT_MARKER     0x080u    /* marker-start, -mid, -end */
#define LNV_SVG_LEFT_STYLE      0x100u    /* a rule or a value that is not read */
#define LNV_SVG_LEFT_GRADIENT   0x200u    /* focal point, or more than 16 stops: something near is drawn */
#define LNV_SVG_LEFT_BLEND      0x400u    /* mix-blend-mode, vector-effect, paint-order */
#define LNV_SVG_LEFT_BROKEN     0x800u    /* bad path data (drawn up to there), a missing or circular reference */

typedef struct LnvSvgReport {
    uint32_t size;                        /* = sizeof(LnvSvgReport) */
    uint32_t left_out;                    /* LNV_SVG_LEFT_* */
    uint32_t count;                       /* how many times */
    uint32_t line, column;                /* of the first, or of the error; from 1; 0 = none */
    char message[128];                    /* about the first, or the error */
} LnvSvgReport;
LNV_INLINE LnvSvgReport lnv_svg_report_init(void);

typedef struct LnvSvgDesc {
    uint32_t size;                        /* = sizeof(LnvSvgDesc) */
    const void *data;                     /* UTF-8, borrowed for the call */
    size_t data_size;
    LnvSvgFlags flags;
    LnvSvgLimits limits;
} LnvSvgDesc;
LNV_INLINE LnvSvgDesc lnv_svg_desc_default(void);

/** true: the first bytes look like an SVG file. */
LNV_API bool lnv_svg_detect(const void *data, size_t size);

/** SVG to LNVD. `report` optional. Opens no file and no connection, runs nothing, calls nothing back.
 *  LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (not well-formed XML, or no <svg>), LNV_ERR_UNSUPPORTED (not UTF-8; with
 *  STRICT: something was left out), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY. */
LNV_API LnvResult lnv_svg_compile(LnvContext *ctx, const LnvSvgDesc *desc, uint8_t **out_data, size_t *out_size,
                                  LnvSvgReport *report);   /* free with lnv_free(allocator of ctx, *out_data, *out_size, 4) */

/** lnv_svg_compile and lnv_drawing_create in one, with every part. */
LNV_API LnvResult lnv_svg_load(LnvContext *ctx, const LnvSvgDesc *desc, LnvDrawing **out_drawing, LnvSvgReport *report);
```

任何线程都能解析；没有共享状态。解析很慢的大图放到工作线程，`LnvDrawing` 拿回来再用。

### 3.1 收什么

SVG 标准把“当图片用、不许动、不许读外面、不许运行”的用法叫 *secure static mode*（SVG 2 §2.2.6）；这里就是它的一个子集。

| 类别 | 收 |
|---|---|
| 结构 | `svg`（可以嵌套）、`g`、`defs`、`symbol`、`use`、`a`（当 `g`）、`switch`（画第一个没有条件属性的孩子）、`title`、`desc`、`metadata`（跳过，不算省略） |
| 形状 | `path`（全部命令，圆弧转成三次曲线）、`rect`（`rx`、`ry`）、`circle`、`ellipse`、`line`、`polyline`、`polygon` |
| 画笔 | 颜色、`none`、`currentColor`、`url(#id)` 带后备颜色、`linearGradient`、`radialGradient`、`stop`，`gradientUnits`、`gradientTransform`、`spreadMethod`、`href` 继承 |
| 填充和描边 | `fill`、`fill-rule`、`fill-opacity`、`stroke`、`-width`、`-opacity`、`-linecap`、`-linejoin`、`-miterlimit`、`-dasharray`、`-dashoffset` |
| 组合 | `opacity`、`clip-path`、`clip-rule`、`clipPathUnits`、`mask`、`maskUnits`、`maskContentUnits`、`mask-type`、`display`、`visibility`、`overflow`（`symbol` 和里层 `svg`） |
| 位置 | `transform`（全部六种）、`viewBox`、`preserveAspectRatio`、`x`、`y`、`width`、`height` |
| 样式 | 属性、`style="…"`、`<style>`；`var(--名字, 后备)` 取后备（没有后备就当没写，记 `STYLE`） |
| 颜色写法 | `#rgb`、`#rgba`、`#rrggbb`、`#rrggbbaa`、`rgb()`、`rgba()`、`hsl()`、`hsla()`、148 个颜色名、`transparent` |
| 长度 | 数字、`px`、`pt`、`pc`、`mm`、`cm`、`in`、`em`、`rem`（都按 16）、`%` |

命名空间：没有前缀的、或者前缀指到 `http://www.w3.org/2000/svg` 的是 SVG；别的（`sodipodi:`、`inkscape:`）连同里面的一起跳过，不算省略。`href` 和 `xlink:href` 都认，`href` 优先。

`<style>`：选择器收元素名、`.类名`、`#编号`、`*` 和它们连写（`path.a`），用逗号分开；优先级按 CSS（编号、类、元素，后写的赢，`style` 属性最高，写成 XML 属性的最低）。`!important` 当作比所有普通规则都高。带空格、`>`、`+`、`~`、`:`、`[` 的规则和 `@media`、`@font-face`、`@import` 整条跳过，记 `STYLE`。最多 1024 条规则；类和编号先算哈希，配对的总次数不超过 1600 万。

### 3.2 遇到不收的怎么办

默认尽量画出来，并在 `LnvSvgReport` 里说；`LNV_SVG_STRICT` 时是错误。`svgc` 默认严格。

| 遇到 | 怎么办 |
|---|---|
| `<text>`、`<image>`、`<foreignObject>` | 不画，其余照画。工具的提示写：先在绘图软件里把文字转成轮廓 |
| `filter`、`mix-blend-mode`、`marker` | 元素照画，不带它 |
| `pattern` 当画笔 | 用 `url(#p) red` 里的后备颜色，没有就不画 |
| 径向渐变的焦点 `fx`、`fy` 不在圆心 | 当在圆心 |
| 渐变超过 16 段 | 反复去掉对结果影响最小的一段，直到 16 段（最多收 256 段） |
| 动画元素、脚本、`on…` 属性 | 忽略，画基础值 |
| `href="http…"`、`href="file…"`、`url(other.svg#a)`、`data:` | 当没有。**解析器里没有任何打开文件或网络的代码** |
| 引用的编号不存在、循环引用 | `use`：不画。`clip-path`：当没写；`mask`：整个元素不画。后两条是 CSS Masking 1 的规定（没有裁剪；蒙版算全透明） |
| `d` 写错 | 画到出错的命令之前（SVG 2 §9.5.4 的规定） |
| 属性的值看不懂 | 当没写 |
| 坐标、宽度不是有限数，或者绝对值大于 1048576 | 那个形状不画，记 `BROKEN` |

### 3.3 怎么算

1. **一遍读成小的树**（一块内存里，下标代替指针），因为 `use` 和渐变可以指到后面。再走一遍树，直接写命令。
2. **自然大小**：`width`、`height` 是绝对长度时用它；缺一个时按 `viewBox` 的比例补；都没有或是百分比时用 `viewBox` 的宽高；连 `viewBox` 也没有时 300 × 150（浏览器的默认）。
3. **`use`**：相当于一个 `g`，多一个 `translate(x, y)`；指到 `symbol` 或 `svg` 时用它自己的 `width`、`height`。最多套 16 层；展开以后的形状总数受 `max_drawn` 限制，所以每层引用十次、套十层的文件在 65536 个形状处停下，返回 `LNV_ERR_LIMIT_EXCEEDED`。路径数据只存一份。
4. **渐变**：直线渐变经过任何仿射变换仍是直线渐变，直接算出新的两个点，不需要画布的变换。径向渐变在均匀缩放和旋转下还是圆，也直接算；否则带变换，要 `shapes` 部分。按包围盒的渐变，盒的宽或高是 0 时不画；直线渐变两点重合时用最后一段的颜色。SVG 的渐变按直通颜色插值，画布按预乘的：相邻两段颜色和不透明度都不同时，在中间补上按直通算好的段（16 段里还有空位时最多补 3 个）。
5. **不透明度**：只有一个形状、而且只有填充或只有描边时，乘进颜色。一组里各形状的包围盒互不相交时，逐个乘进去。其余用一层。需要图层的嵌套超过 6 层时，最里面的改成逐个乘，记 `BLEND`。
6. **描边**：元素的变换留成变换命令，不乘进坐标里，这样线宽在不等比缩放和倾斜下也对（画布在元素自己的坐标里量线宽）。半透明的描边可能盖住自己：先不透明地画进一层，再整层半透明；只有一条直线段的不用。
7. **裁剪**：只有一个形状时直接用它的路径（矩形且没有旋转时用裁成矩形，更快）；几个形状的包围盒互不相交、规则相同时拼成一条路径；其余当蒙版画（白色、按不透明度），要 `masks` 部分。`clipPath` 自己还有 `clip-path` 时两个都裁。
8. **整理填充的路径**：画布用切耳朵的办法填充，路径和自己相交、或者两个轮廓部分重叠时填得不对（`RFC-0007` §7 写明的限制）。所以解析时把每条填充的路径展平，用网格查有没有相交；没有就保留原来的曲线；有就先把坐标放大到最长边 16384（`lnv_path_boolean` 的格子是 1/1024，直接算 24 个单位大的图标太粗），用它合成不相交的轮廓再缩回来，精度是自然大小的 1/8192（画到 2048 像素以内误差不到四分之一像素，更大时看得出折线）。超过 20000 段的路径不查，记 `BROKEN`。描边不需要整理。
9. **虚线**：奇数个写两遍；和为 0 当实线；超过 64 个时当实线并记 `STYLE`。
10. 同一条路径先填后描，各是一个命令。空的组、完全透明的东西不写命令。

## 4. 离线工具 `tools/svgc`

```
svgc build <文件.svg>... -o <icons.c> --header <icons.h> [--prefix app_icon_] [--current black] [--allow text,filter,...]
svgc build <文件.svg> -o <图.lnvd>
svgc check <文件.svg>...            只报告省略了什么
svgc info  <文件.lnvd|文件.svg>     大小、命令数、点数、要哪些部分
```

- 默认严格：有任何省略就失败并说出文件、行、列；`--allow` 点名放行。
- `--current black`：把这个颜色都改成 `currentColor`。Material 之类的图标写死黑色或干脆不写（不写就是黑色），这样编出来就跟着文字变色。
- 生成的 `.c` 每个图一个 `static const uint32_t` 数组和一个函数：

```c
/* icons.h（生成的） */
LnvResult app_icon_home(LnvContext *ctx, LnvDrawing **out_drawing);
```

  函数里只写这张图真的要的 `lnv_drawing_part_*()`；数据 `borrow = true`，不复制。没有叫到的图标连数据一起被链接器裁掉。
- 名字从文件名来：小写，不是字母数字的变成 `_`，数字开头前面加 `_`；重名是错误。
- 输出只由输入决定，同样的文件编出同样的字节。
- CMake：`lnv_add_svg(<目标> FILES a.svg b.svg PREFIX app_icon_ HEADER icons.h [CURRENT black] [ALLOW ...])`，交叉编译时用本机的 `svgc`（和 `layoutc` 同一个办法）。
- `.lnvd` 可以放进 `.lnvpak`，运行时 `lnv_drawing_create`。

## 5. 上限

| 什么 | 默认 | 到了怎么办 |
|---|---|---|
| 文件 | 4 MiB | `LIMIT_EXCEEDED` |
| 元素、每个元素的属性、嵌套、名字长度 | 16384、64、64、256 字节 | 同上 |
| `<style>` 的文字、规则 | 64 KiB、1024 条 | 同上 |
| `use` 的层数、`href` 继承渐变的层数 | 16、8 | 那个元素不画，记 `BROKEN` |
| 展开后的形状 | 65536 | `LIMIT_EXCEEDED` |
| 所有路径的点 | 262144；一条路径 65536（画布的上限） | 同上；一条路径超过时不画，记 `BROKEN` |
| 解析时借用的内存 | 文件大小的 8 倍加 1 MiB | 超过就是 `LIMIT_EXCEEDED` |
| LNVD | 16 MiB | 同上 |
| 画一遍一共经过的点和动词（同一段路径画几次算几次） | 2097152 | 同上。解析和 `lnv_drawing_create` 都查：几个字节的 `use` 可以把一条大路径画上万次 |

任何输入都在线性或 `n log n` 的时间里结束；没有递归。

## 6. 在界面里用

### 6.1 跟着文字颜色的图标

```c
/* 接在 LnvIconDesc 末尾；kind = LNV_ICON_DRAWING 时用 */
#define LNV_ICON_DRAWING 2u
    LnvDrawing *drawing;                   /* retained until the icon is replaced or removed, or the LnvUi goes */
#define LNV_ICON_FLAG_RECOLOR 0x4u         /* DRAWING only: LNV_DRAWING_RECOLOR */

/** lnv_ui_icon_register for a drawing. */
LNV_API LnvResult lnv_ui_icon_register_drawing(LnvUi *ui, const char *name, LnvDrawing *drawing, LnvIconFlags flags);
```

```c
LnvDrawing *home = NULL;
if (app_icon_home(ctx, &home) == LNV_OK) {
    (void)lnv_ui_icon_register_drawing(ui, "home", home, 0);
    lnv_drawing_release(home);
}
```

之后 `Icon`、`MenuItem`、`TabView`、`ToolBar`、命令面板，凡是写图标名字的地方都能用 `"home"`。`currentColor` 就是控件算好的前景色，所以按下、禁用、选中、换主题、高对比度时自动跟着变，过渡也有。前景色半透明时（禁用的控件），整个图标一起半透明，和位图图标一样。图标里写死的别的颜色保持原样：两种颜色的图标，让主色写 `currentColor`，点缀色写死。整个图标没写 `currentColor` 又想变色，用 `svgc --current` 或 `LNV_ICON_FLAG_RECOLOR`。

按自然大小的比例放进图标的方框里，居中，不拉伸。注册的上限（1024 个名字）不变；`LNV_ICON_VECTOR` 的 1024 个动词的上限不管它。

### 6.2 插图

```c
LnvValue v;
lnv_render2d_image_from_drawing(render2d, drawing, &v.u.image);
v.type = LNV_VALUE_IMAGE;
lnv_node_set(ui, picture, LNV_PROP_SOURCE, &v);
```

`fit`、`tint`、量大小都按图片的规矩。`currentColor` 在 `Image` 里是它继承的前景色，所以深色主题里插图的线条会变浅（插图里要这么画）。`lnv_canvas_draw_image` 没有参数传这个颜色，所以画布内部有一个“当前颜色”，默认黑：`Image` 画之前设成自己的前景色，画完还原（内部函数，不在公共头文件里）。应用自己叫 `lnv_canvas_draw_image` 时 `currentColor` 是黑色；要别的颜色用 `lnv_canvas_draw_drawing`。`Image` 控件没有“写一个 `.svg` 的路径”这种属性：现在的位图也没有，来源由应用给。

布局文件：`source = "res://welcome.svg"` 交给应用的 `resolve_image`，应用按扩展名叫 `lnv_svg_load` 或生成的函数，返回上面的图片。布局运行时不链接 SVG。

### 6.3 动

尺寸、不透明度、变换、颜色的过渡都是控件的，每一帧重新画，没有位图变糊的问题。图里的部件单独动不行，见 §10。

## 7. 体积和速度

| 量什么 | 目标 |
|---|---|
| 不用这些的界面程序 | 多 0.3 KB 以内（图片表里的一个判断、图标的一个分支） |
| 播放（`drawing.c`），不算画布自己的 | 4 KB 以内；`shapes`、`masks` 两部分各 1 KB 以内（它们会带上画布的虚线着色器、混合层） |
| 解析（`Ext::Svg`），不算 `lnv_path_boolean` | 22 KB 以内：XML 4，样式和颜色 6，路径数据 3，树和命令 7，整理 2 |
| 一个 24 × 24 的描边图标的数据 | 600 字节以内 |
| 不用 `shapes`、`masks` 的图：`drawing.unused_parts` | 程序里没有虚线着色器、没有混合层 |
| 解析 100 KB 的插图 | 5 毫秒以内（开发机，单线程） |
| 画 50 个 24 像素的图标 | 和现在 50 个 `LNV_ICON_VECTOR` 相差 10% 以内 |
| 画一张 500 条路径的插图 | 先量再定。路径每帧重新三角化，超过 1 毫秒 CPU 就登记到 `TECH_DEBT.md`，再考虑在 `LnvDrawing` 里按大小缓存三角形（仍然不是位图） |

CMake 选项 `LNV_ENABLE_SVG`，默认关（`TASKS.md` 已定），CI 的预设都打开。播放在 Render2D 里，不受它影响。

## 8. 分几批做

1. 格式、检查、播放、当图片用、图标（手写几份 LNVD 当测试）。
2. `Ext::Svg`：XML、形状、变换、纯色、描边、`use`、样式；`fuzz_svg`、`fuzz_drawing`。
3. 渐变、裁剪、蒙版、不透明度、整理。
4. `svgc`、`lnv_add_svg`、指南、把 `assets/branding` 里的图和一套图标用进画廊。

## 9. 测试

- **格式**：每条命令画出来和直接叫画布函数逐像素相同；每个字段改坏一次都被拒绝，说得出是哪里；每个字节处截断。
- **解析**：每个元素、属性、单位、颜色写法各一个小用例，对照写死的 LNVD 命令列表。路径数据的怪写法（`M1-2.5.5`、`a` 的标志连写、`e` 指数、相对命令、`z` 之后继续）。`preserveAspectRatio` 十种。样式的优先级表。
- **画面对照**：约 40 个手写的 SVG，期望图用固定版本的 resvg 生成（它已经是品牌图标的构建期工具，见 `tools/brand/export.py`），存进仓库；允许边缘 1 个像素内的覆盖率差别，面积内差 2 级以内。五个后端。
- **任意大小**：同一张图画成 16、24、100、2000 像素，和把坐标先乘好再画的结果一样。
- **颜色**：`currentColor` 在填充、描边、渐变段、`use` 继承里；`RECOLOR`；`tint`；图标在按下、禁用、换主题时。
- **省略**：§3.2 每一行一个文件，默认时画什么、记哪一位、行列对不对；严格时的错误。
- **安全**：`<!DOCTYPE>` 带一万个实体；`use` 套十层每层十次；自己引用自己（`use`、渐变、裁剪、蒙版）；外部引用（测试里没有网络和文件的接口可叫，另用链接检查确认 `Ext::Svg` 的目标文件不引用任何打开文件、网络、启动进程的函数）；每次分配失败。
- **fuzz**：`fuzz_svg`（文件到 LNVD 再到 `lnv_drawing_create`，后者必须总是成功）、`fuzz_drawing`（任意字节）。
- **工具**：同样的输入同样的字节；生成的 `.c` 在三种编译器上没有警告，也能当 C++ 编译；重名、非法名字。
- **参考图**：`ui_svg_icons`（一排图标，三种状态，深浅两张）、`svg_illustration`，五个后端。
- **体积**：§7 每一行，`drawing.unused_parts` 进 CTest。
- 统计一遍：Lucide、Material Symbols、Fluent、KDE Breeze 四套图标各随机 200 个，加几十张 Inkscape、Illustrator、Figma 导出的插图（图标几乎用不到 `pattern`、`marker`、`mix-blend-mode`、渐变的焦点，插图才会），用 `svgc check` 记下每一种省略的比例，由这个数决定要不要加这四样。文件只在本机用，不放进仓库，许可证各不相同。结果在 §10.1。

## 10. 不做什么

- **文字**：要字体、排版、`textPath`、沿用网页的字体规则。绘图软件都能转成轮廓。
- **滤镜**：画布有自己的滤镜，但和 SVG 的滤镜图不是一回事。
- **动画、脚本、事件、链接**：要动的矢量图用以后的 Lottie 模块。
- **外部引用和内嵌位图**：安全，也为了一张图就是一段数据。
- **`pattern`、`marker`、渐变焦点、`mix-blend-mode`、`vector-effect`、`paint-order`、嵌套的 CSS 选择器、`@media`、自己定义的 CSS 变量**：图标和插图里少见，数过了（§10.1）。格式留了版本号，以后能加。
- **图里部件的单独控制**（按编号改颜色、动某一条路径）：需要对象树，和“一段只读数据”矛盾。要动的图标在画布上画，或拆成几张。
- **`color()`、`lab()` 之类的宽颜色**：等 `RFC-0055` 做完，再决定格式要不要第 2 版。
- **`.svgz`**：先解压再给我们。
- **导出 SVG**。
- **当成通用的 SVG 查看器**：不追求和浏览器逐像素一致，也不跑 W3C 的全套测试。

### 10.1 数出来的

定的规矩是：插图里超过 2% 的就进第一版。2026-12-29 数的，每个来源随机取，最多 200（图标）或 60（插图）个，读的是元素、属性和样式，不画。

| | 图标 800 个 | 插图 649 张 | 决定 |
|---|---|---|---|
| `pattern` | 0 | 2（0.3%） | 不加 |
| `marker` | 0 | 3（0.5%） | 不加 |
| `mix-blend-mode` | 0 | 5（0.8%），集中在 Figma 导出的 | 不加 |
| 渐变的焦点（`fx`、`fy`） | 0 | 4（0.6%） | 不加 |
| 渐变超过 16 段 | 0 | 0 | 照 §3.2 |
| `var(--名字, 后备)` | 0 | 34（5.2%） | **加**：取后备值 |
| `paint-order` | 5（0.6%），多数写的是默认顺序 | 5（0.8%） | 不加 |
| 径向渐变带变换 | 0 | 101（15.6%） | 本来就收 |
| `clip-path`、`mask`、虚线 | — | 40（6.2%）、12（1.8%）、7（1.1%） | 本来就收 |
| `<style>` | Breeze 里 79% | — | 本来就收 |
| `filter` | 0 | 85（13.1%），几乎都是 Figma 导出的阴影和模糊 | 不收，提示里说 |
| 文字、`image`、外部引用 | 0 | 37（5.7%）、7（1.1%）、1 | 不收，提示里说 |

图标：Lucide（`lucide-static` 1.96.0）、Material Symbols（`@material-symbols/svg-400` 0.51.0）、Fluent（`@fluentui/svg-icons` 1.1.348）、KDE Breeze 6.33.0。插图：GitLab（`@gitlab/svgs` 3.177.0）、Fluent emoji（Figma 画的，树 `1ffb34c7`）、Noto emoji（Illustrator，`2D/svg` 树 `7f195353`）、OpenMoji 17.0.0、Devicon 2.18.0、flag-icons 7.10.0、Docusaurus（树 `a6c9d931`）、Inkscape 自带的例子、Breeze 64 像素以上的，和 GitHub 上搜到的 Illustrator、Inkscape、Figma 导出各 60 张。包的 SHA-256：

```
e1e6d57c1d6c0552c6fff61caff02af857ea46d65c37e9c370b68e6c6dbe15e3  breeze-icons-6.33.0.tar.xz
55faf332b704730797ac13af8158324f35ac6e700076f9850c537d342a21ee58  lucide-static-1.96.0.tgz
1309760a7a0593dc74b054aefa33e016839a6f6b07849741d269734631db93d7  material-symbols-svg-400-0.51.0.tgz
480f00b88a01e901091be5fe3dfa2aeece46d3ad31da68414327a7e6161b0183  fluentui-svg-icons-1.1.348.tgz
be45e897845ec83b7f2aff4fe6fb1918a43f2d04a0dbfd3e9b3432bc06f8159a  gitlab-svgs-3.177.0.tgz
23b5d0751ccb12bb25ee94911f36c4c8d876f3096b47487a153c5628d49db534  devicon-2.18.0.tgz
c2d5c433157b9acc4b712559ad4333405f781d77be14925e787a8e5885d1872b  flag-icons-7.10.0.tgz
55ee7d13485dec86e9f38c1f3a645a13382d33ff97c0cd845ee824b0aef45e68  openmoji-17.0.0.tgz
```

## 11. 出处

- SVG 2：*secure static mode*（§2.2.6）<https://www.w3.org/TR/SVG2/conform.html>；结构、`use`、`symbol` <https://www.w3.org/TR/SVG2/struct.html>；路径数据和出错时的规定 <https://www.w3.org/TR/SVG2/paths.html>；渐变 <https://www.w3.org/TR/SVG2/pservers.html>
- 裁剪和蒙版：<https://www.w3.org/TR/css-masking-1/>；颜色名：<https://www.w3.org/TR/css-color-4/#named-colors>
- XML：<https://www.w3.org/TR/xml/>；选型见 `ADR-0023`

## 12. 审代码时先看哪里

1. `lnv_drawing_create` 的检查：播放完全相信它。
2. 偏移加长度的写法，`字数 << 8` 能不能让游标走回头路或者不动。
3. `use` 展开的计数在每一条路上都加了，包括裁剪和蒙版里面的。
4. 样式和继承：`currentColor` 是在用到的地方算，不是在定义的地方算；`opacity`、`clip-path`、`mask` 不继承。
5. 按包围盒的渐变和裁剪，用的是元素自己的盒，不含描边、不含变换。
