# RFC-0052：自己写的滤镜，和一批现成的画面效果

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-03`（剩下的部分）、`T6-FX-04b`（自定义滤镜、内置效果）
- 模块：`Lunivect::Render2D`；`Lunivect::UI` 只是让 `filter`、`backdropFilter` 收得下
- 取代：`RFC-0029` §3.2 里还没有做的那些滤镜，§3.3，§3.6

## 1. 做什么

滤镜现在有 10 种，都在 `LnvFilterOp` 里，用界面的程序全都带着。剩下要做的有十几种，每个程序只用得上一两种。所以不再往里加，而是开一个口子：**一种滤镜就是一个着色器加几个数**，应用可以自己写；框架带的一批也走这个口子，谁叫到哪一个，才链接哪一个。

| 要什么 | 用什么 |
|---|---|
| 标题栏底下越往上越糊（苹果那种） | `backdropFilter` 加 `lnv_effect_progressive_blur` |
| 甩出去的拖影、冲过来的感觉、转起来的感觉 | `lnv_effect_directional_blur`、`_zoom_blur`、`_spin_blur` |
| 照片：暗角、色散、锐化、色相 | `lnv_effect_vignette`、`_chromatic_aberration`、`_sharpen`、`_hsl` |
| 老电视、故障、马赛克、点阵 | `lnv_effect_scanlines`、`_glitch`、`_pixelate`、`_dots` |
| 水面、热浪、漩涡、按一张图扭 | `lnv_effect_wave`、`_ripple`、`_swirl`、`_displace` |
| 浮雕按钮（图层样式里的“斜面和浮雕”） | `lnv_effect_bevel` |
| 绿幕抠像 | `lnv_effect_chroma_key` |
| 别的 | 自己写一个 `.hlsl`，§3 |

不做：
- 帧反馈（频谱拖尾）：要跨帧留一张图，界面不重画时它也得动。1.0 之后有人要再做。
- `LnvLayerStyle` 那样的大结构：投影、内阴影、外发光、内发光、描边、颜色叠加现在的滤镜都有，照次序排进一串就是，指南里写一张对照表。
- 光效预设（流光边框、聚光、霓虹、新拟态）：由已有的描边、渐变、阴影、辉光拼出来，指南里各写一段，不加接口。
- 给滤镜一个“时间”：界面不动时不重画，时间没有用。会动的效果有一个相位参数，由应用或过渡去动它。

## 2. 接口（`render2d.h`）

```c
#define LNV_FILTER_CUSTOM 11u              /* u.custom: a shader of the application, or one of lunivect/render2d_effects.h */

/* A shader that works on the pixels of a layer. Static data: it has to stay as long as any LnvRender2D that has drawn with it, and is
 * recognised by its address. tools/shaderc writes one ("mode": "render2d_filter"). @stability experimental */
typedef struct LnvFilterEffect {
    uint32_t size;                         /* = sizeof(LnvFilterEffect) */
    const LnvGpuShaderDesc *fragment;      /* one per shader format; the device's is used */
    uint32_t fragment_count;
    uint32_t passes;                       /* 1..4: runs so often, each time on what came out before; lnv_pass tells which it is */
    const char *debug_name;                /* optional */
    const void *internal;                  /* NULL */
} LnvFilterEffect;

#define LNV_FILTER_CUSTOM_WHOLE 0x1u       /* the shader looks at any place of the image, not only within `outset` */
#define LNV_FILTER_CUSTOM_CLAMP 0x2u       /* beside the layer its edge pixels repeat, and the result keeps its size */

typedef struct LnvFilterCustom {
    LnvGpuTexture texture;                 /* optional: lnv_texture(); borrowed until the frame ends */
    const LnvFilterEffect *effect;
    const void *internal;                  /* set by lnv_filter_custom(): without it the filter is refused */
    float outset;                          /* DIP, 0..256: how far around a pixel the shader looks (all passes together), and how much
                                            * larger the result is; a `blur` adds three times its sigma */
    float blur;                            /* DIP, >= 0: sigma of lnv_blurred(); not together with `texture` */
    uint32_t flags;                        /* LNV_FILTER_CUSTOM_* */
    float params[16];                      /* lnv_param[0..3] */
} LnvFilterCustom;

LNV_API LnvFilterOp lnv_filter_custom(const LnvFilterEffect *effect, float outset, const float *params, uint32_t param_count);
```

它和别的滤镜一样放在一串里，前后可以接别的；`LnvCanvasLayer.filters`、`LnvCanvasBackdrop.filters`、控件的 `filter`、`backdropFilter`、主题里 `FILTERS` 类型的令牌都收。`LnvFilterOp` 的大小不变（`u` 里留的 96 字节正好够）。

1. **出错**：`effect` 是 NULL、`size` 太小、没有这个设备的格式、`passes` 不是 1..4、数不是有限数、`outset` 或 `blur` 超出范围、`texture` 和 `blur` 都给了：和别的滤镜一样，在 `push_layer` 时记到画布上，这一层不画，别的照画；控件的属性不收这样的值。驱动不收着色器时不是调用者的错：写一条日志，这一层不加这个效果照样画，以后也不再试。
2. **缓存**：每个 `LnvRender2D` 记住用过的效果（着色器和管线），销毁时放掉。没有上限：效果是静态数据，程序里有几个就是几个。
3. **过渡**：两串滤镜对应的位置是同一个 `effect`、同一张 `texture` 时，`params`、`outset`、`blur` 逐个数插值；不同时没有过渡，和现在种类不同的滤镜一样。从没有滤镜过渡过来（或者反过来）时，那一头是 `params` 全 0，所以想要平滑地出现的效果，在 `params` 全 0 时要原样输出。
4. **`backdropFilter` 和减少透明**：和现在的规则一样，`params` 不影响。
5. 不透明的层加了它以后当成不再是不透明的。
6. **边**：层的外面是空的，照片加了模糊或者扭曲以后，边上会透出背景；`LNV_FILTER_CUSTOM_CLAMP` 让边上的像素往外重复。毛玻璃（`backdrop`）在画布的边上总是重复。

## 3. 自己写一个

`tools/shaderc/shaderc.py` 加一种 `"mode": "render2d_filter"`，把应用的 `.hlsl` 包进 `include/lunivect/shaders/render2d_filter.hlsli`，输出一个头文件，里面是每种格式的着色器和一个函数 `const LnvFilterEffect *lnv_filter_effect_<name>(void)`。

```hlsl
struct LnvFilterInput
{
    float2 pos;    // DIP, in the coordinates in which the layer was pushed
    float4 rect;   // the bounds of the layer in the same coordinates: x, y, width, height
    float  px;     // how many pixels one DIP is
};

float4 lnv_filter(LnvFilterInput i);       // written by you: the new colour, sRGB, premultiplied

float4 lnv_source(float2 pos);             // the image at a place, bilinear; transparent outside
float4 lnv_blurred(float2 pos);            // the same after a blur of `blur` DIP
float4 lnv_texture(float2 uv);             // the extra texture, clamped to its edge
float4 lnv_param[4];                       // params[0..3], [4..7], ...
uint   lnv_pass;                           // 0 .. passes - 1
```

- `pos` 是推这一层时的坐标，不是像素：缩放、旋转、只露出一半都不影响效果长在哪里。`rect` 是整层的 `bounds`，不是看得见的那一块；用在控件的 `filter` 上时是控件自己的框，不管孩子和投影伸出去多远。
- 只把采样加起来的（模糊、扭曲），在文件里写 `#define LNV_FILTER_STORED`，颜色就是目标里存的样子，省掉 sRGB 的来回换算。
- `outset` 说清楚着色器往外看多远：框架按它把层画大一点，边上才有东西可读。看得更远会读到透明。
- 只能看到这一层自己。要看背后的，把它放进 `backdropFilter`。

指南里写一个完整的例子（热浪），连编译的命令。

## 4. 现成的（`include/lunivect/render2d_effects.h`）

每个函数返回一个填好的 `LnvFilterOp`，在自己的 `.c` 里带自己的着色器（`src/render2d/effects/`）。长度都是 DIP，角度都是弧度，位置都是层的坐标。`amount` 一类的强度从 0 开始，0 就是原样。

```c
LNV_API LnvFilterOp lnv_effect_directional_blur(float angle, float length);            /* `length`: from one end to the other */
LNV_API LnvFilterOp lnv_effect_zoom_blur(LnvVec2 center, float amount);                /* 0..1: how much of the way to `center` */
LNV_API LnvFilterOp lnv_effect_spin_blur(LnvVec2 center, float angle);
/* Sigma `from_sigma` at `from`, `to_sigma` at `to`, in between and beyond along that line. */
LNV_API LnvFilterOp lnv_effect_progressive_blur(LnvVec2 from, LnvVec2 to, float from_sigma, float to_sigma);
/* Red and green of `map`, stretched over the layer, move the image: 0.5 not at all, 1 by `x`, `y`. */
LNV_API LnvFilterOp lnv_effect_displace(LnvGpuTexture map, float x, float y);
LNV_API LnvFilterOp lnv_effect_convolve(const float kernel[9], float divisor, float bias); /* 3 x 3 pixels, row by row */
LNV_API LnvFilterOp lnv_effect_sharpen(float amount, float sigma);                     /* unsharp mask */
LNV_API LnvFilterOp lnv_effect_bevel(float size, float angle, float highlight, float shadow);
LNV_API LnvFilterOp lnv_effect_vignette(float amount, float radius, float softness, LnvColor8 color); /* shares of half the diagonal */
LNV_API LnvFilterOp lnv_effect_chromatic_aberration(float amount);                     /* DIP at the corners */
LNV_API LnvFilterOp lnv_effect_pixelate(float cell);
LNV_API LnvFilterOp lnv_effect_dots(float cell, float gap);                            /* a panel of round lamps */
LNV_API LnvFilterOp lnv_effect_scanlines(float spacing, float strength);
LNV_API LnvFilterOp lnv_effect_glitch(float amount, uint32_t seed);                    /* another seed: another moment */
LNV_API LnvFilterOp lnv_effect_wave(float angle, float amplitude, float wavelength, float phase);
LNV_API LnvFilterOp lnv_effect_ripple(LnvVec2 center, float amplitude, float wavelength, float phase, float radius);
LNV_API LnvFilterOp lnv_effect_swirl(LnvVec2 center, float radius, float angle);
LNV_API LnvFilterOp lnv_effect_hsl(float hue, float saturation, float lightness);      /* an angle, and -1..1 */
LNV_API LnvFilterOp lnv_effect_chroma_key(LnvColor8 key, float similarity, float softness, float spill);
LNV_API LnvFilterOp lnv_effect_luminance_to_alpha(void);                               /* bright: opaque, dark: transparent */
```

（亮度变不透明度不用颜色矩阵做：矩阵算的是解了预乘的颜色，白色形状柔化的边会变成硬边。）

1. **长的模糊**：`directional`、`zoom`、`spin` 走两遍，每遍 16 次采样，第二遍的步子是第一遍的十六分之一，合起来 256 个点，拉得再长也没有条纹。
2. **`progressive_blur`** 用现有的高斯模糊做四张（大的那个 sigma 的八分之一、四分之一、一半、全部），按位置在相邻的两张之间过渡。
3. 强度是 0 时这一步整个省掉，不多一遍绘制：`LnvFilterEffect.internal` 告诉渲染器前几个数全是 0 就什么都不变。
4. **`convolve`** 不改不透明度，对解了预乘的颜色算；`bevel` 用 `blur` 把不透明度变成高度。
5. 参数不是有限数或者超出范围时，函数把它夹到最近的合法值（`NaN` 当 0），不返回错误：它没有地方返回，而且一个坏的强度不该让一层消失。

## 5. 蒙版

不加接口：图层加混合模式已经能做，指南写清楚怎么拼。

| 要什么 | 怎么做 |
|---|---|
| 用一个形状（或图片、文字）当蒙版 | 内容放一层，里面再推一层 `LNV_CANVAS_BLEND_DST_IN`，画蒙版 |
| 挖掉 | `DST_OUT` |
| 几个蒙版合起来 | 都画进那一层：并集直接画，交集再套一层 `DST_IN`，异或 `XOR` |
| 按亮度 | 那一层加 `lnv_effect_luminance_to_alpha()` |
| 羽化 | 那一层加 `lnv_filter_blur()` |

## 6. 体积和速度

| 量什么 | 目标 |
|---|---|
| 不用自己写的滤镜、也不用这批效果的界面程序 | 多 2 KB 以内 |
| 每个效果，只带 D3D11 和 D3D12 | 6 KB 以内 |
| `render2d.unused_styles`、`ui.unused_parts` | 没有叫到的一个都不在 |
| 1080p 一层，单遍的效果，集成显卡 | 0.5 毫秒以内；`directional`、`zoom`、`spin` 1.5 毫秒以内 |

做完以后量的（MSVC x64，Release，链接后）：不用的界面程序多约 2.8 KB（滤镜的混合 1.6 KB，`filter.c` 1.0 KB），比目标多一点。每个效果的着色器带 D3D11 和 D3D12 时是 4.4–9.5 KB，`bevel`、`convolve`、`glitch`、`hsl`、`sharpen`、`chroma_key`、`vignette` 七个超过了 6 KB：算的东西多，不再压。带上 Vulkan 每个再加 3.7–9 KB。第一次用到时另有 7.5 KB 公用的代码。速度在 RTX 4070 Laptop 上量，单遍的 0.01–0.23 毫秒，三种长模糊 0.23–0.31 毫秒；没有集成显卡可量。

## 7. 测试

- 逐像素：每个效果和 C 里照公式写的慢算法对照（误差 2 级以内），在 1 倍、1.5 倍、旋转 30°、只露出四分之一时各一次。
- 每个效果 `params` 全 0 时原样输出。
- `outset`：正好看这么远的着色器，在层的边上、在画布的边上、被裁剪时都对；`WHOLE` 时也对。
- `lnv_blurred` 和单独的高斯模糊一样；两遍的 `lnv_pass`。
- 一串里放在最前、中间、最后；和 `opacity`、混合模式、`backdropFilter`、sRGB 目标一起。
- 坏的描述、没有这个格式、驱动不收的着色器、同一帧里用七十种。
- 过渡：同一个效果、不同的效果、一边没有。
- 参考图一张，二十种都在上面，五个后端。
- `tools/shaderc` 的用例：应用自己的 `.hlsl` 编得出来，写错时报的行号是应用文件里的。
