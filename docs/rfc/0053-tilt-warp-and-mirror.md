# RFC-0053：倾斜和翻转的卡片、扭曲的图层、把一块界面再画一份

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-08`（3D 图层）、`T6-FX-04b`（网格扭曲、界面当贴图）、`T5-OPUS-E`
- 模块：`Lunivect::Render2D`（扭曲的图层）、`Lunivect::UI`（两个控件）
- 取代：`RFC-0029` §3.5 的网格扭曲、§3.7、§6.1 里除了 3D 视图控件以外的部分

## 1. 做什么

| 例子 | 用什么 |
|---|---|
| 卡片随鼠标倾斜；翻过来看背面；封面流 | 控件 `TiltView` |
| 倒影、缩略图、放大镜、拖动时留在原地的影子 | 控件 `MirrorView` |
| 四角拉到任意位置、旗子一样飘、鼓起来 | `lnv_canvas_push_warp_layer` |
| 把一块界面交给自己的着色器 | 控件的 `filter` 加 `RFC-0052` 的滤镜 |

不做：几张卡片互相穿插（`preserve-3d`）：每个 `TiltView` 各自摊平，前后由 `zIndex` 定；翻书的卷页；给界面的一块区域一张应用拿得到的贴图（上面几样都不需要它，而它要管显存、设备丢失和防循环）。3D 视图控件另写。

## 2. 扭曲的图层（`render2d.h`，新文件 `src/render2d/warp.c`，不用不链接）

```c
#define LNV_CANVAS_MAX_WARP_POINTS 33u     /* in each direction */

#define LNV_CANVAS_WARP_HIDE_BACK 0x1u     /* what is seen from behind is left out */

typedef struct LnvCanvasWarp {
    uint32_t size;                         /* = sizeof(LnvCanvasWarp) */
    const LnvMat4 *matrix;                 /* optional: takes (x, y, 0, 1) of the layer, after `points`, to (x, y, z, w); drawn at x / w, y / w */
    const LnvVec2 *points;                 /* optional: columns * rows, row by row: where the points of an even grid over the bounds go */
    uint32_t columns, rows;                /* 2..LNV_CANVAS_MAX_WARP_POINTS */
    uint32_t flags;                        /* LNV_CANVAS_WARP_* */
} LnvCanvasWarp;

LNV_INLINE LnvCanvasWarp lnv_canvas_warp_default(void);

/** Like lnv_canvas_push_layer, but the finished layer is bent before it is put on the canvas. `layer->bounds` must not be empty.
 *  Ends with lnv_canvas_pop. */
LNV_API void lnv_canvas_push_warp_layer(LnvCanvas *canvas, const LnvCanvasLayer *layer, const LnvCanvasWarp *warp);

/** Turned by `x` and `y` radians around the horizontal and the vertical line through `center`, seen from `distance` DIP in front of it. */
LNV_API LnvMat4 lnv_mat4_tilt(LnvVec2 center, float x, float y, float distance);
/** Takes the corners of `rect` to `corners`: top left, top right, bottom right, bottom left. False: they are no convex shape. */
LNV_API bool lnv_mat4_from_corners(LnvRect rect, const LnvVec2 corners[4], LnvMat4 *out);
```

1. 层先平着画好，再贴到一张网上。所以画的时候不能按画布的裁剪把层切小：平着时在外面的，歪过来可能就看得见。层最大到设备的最大纹理；大到放不下时按比例画小一点，不出错。
2. **清楚**：按扭曲以后最大处的放大倍数画，最多 2 倍。缩得厉害的地方（卡片快侧过去时）沿着缩的方向多采几次样，不闪。
3. **边**是柔的：层的四周多留一个透明像素。
4. `matrix` 里 `w <= 0` 的部分在眼睛后面，裁掉。
5. `points` 之间按双线性；要圆滑就多给几个点。每格画 `4 × 4` 个小四边形，所以透视和双线性的误差看不出来。
6. `layer->filters` 在扭曲以前做（长在卡片上，跟着歪）；`opacity`、`blend` 在以后。
7. 出错和别的图层一样：记到画布上，这一层不画，它里面的命令照样要成对。数不是有限数、`bounds` 是空的、`columns`、`rows` 超出范围：`LNV_ERR_INVALID_ARGUMENT`。
8. 里面可以再推扭曲的图层。`backdrop`（毛玻璃）在扭曲的层里只看得见这一层自己的内容，和别的图层一样。

## 3. `TiltView`（控件 55，单独登记）

最多两个孩子：第一个是正面，第二个是背面。大小照正面。

| 属性 | 编号 | 类型 | 默认 | 说明 |
|---|---|---|---|---|
| `rotateX` | 222 | Float，可以动画 | 0 | 度，上边往里倒为正 |
| `rotateY` | 223 | Float，可以动画 | 0 | 度，右边往里转为正；90 到 270 之间看见背面 |
| `perspective` | 224 | Float | 800 | DIP，眼睛离多远；小的更夸张 |
| `pointerTilt` | 225 | Float | 0 | 度：鼠标在上面时朝它倾斜，最多这么多，离开时慢慢回正 |

1. 四个都是 0 或者没有转时，和一个普通的容器一样画：不开图层，字不变软。
2. **点击、悬停、拖动**落在看得见的那个位置上：把点反过来投影到平面上。侧着（看不见）时什么也点不到。
3. `lnv_node_window_bounds`、读屏的位置、弹出层的锚点、输入法的光标位置，给的是歪了以后四个角的外框。
4. 看不见的那一面不画、不能点、不能聚焦、读屏不报。转到背面时焦点原来在正面里的，移到 `TiltView` 的下一个能聚焦的地方；背面的内容不是左右反的。
5. `pointerTilt` 用弹簧跟着走；鼠标不在上面并且已经回正时不要帧。减少动画时没有它；触摸也没有。
6. 正面和背面里的滚动、输入、动画照常。

内部：`LnvUiClassHooks_` 加一个 `project(ui, n, LnvMat3 *out)`：这个控件的孩子的坐标到控件自己的坐标的单应矩阵。`lnv_uiev_inv_transform_pt_` 和算窗口位置的地方在 `transform` 之后用它。不用 `TiltView` 的程序只多出判断它是不是 NULL。

## 4. `MirrorView`（控件 56，单独登记）

```c
/* Shows what `source` looks like now, once more. LNV_NODE_NONE: nothing. The source goes: nothing is shown any more. */
LNV_API LnvResult lnv_mirror_view_set_source(LnvUi *ui, LnvNode node, LnvNode source);
```

属性用已有的 `fit`（`contain` 是默认）、`tint` 没有。

1. 每一帧把那棵子树再画一遍，缩放到自己的框里：总是新的、任何大小都清楚，不占显存。代价就是多画一遍，所以整个窗口的缩略图不要放十几个。
2. 源的 `visibility` 不是 `visible`、在别的窗口里、还没有排过版：什么也不画。源的 `transform`、`opacity` 不算（倒影自己有自己的）；源里面的照算。
3. 不能点，读屏不报，不改变源的任何状态。没有自己写大小时，大小和源一样。
4. `MirrorView` 在自己的源里面，或者绕了一圈又是自己：里面那一个不画。
5. 倒影：`transform` 上下翻，加 `edgeFade`。指南里写。

## 5. 体积和速度

| 量什么 | 目标 |
|---|---|
| 不用这些的界面程序 | 多 0.5 KB 以内 |
| `warp.c` 和着色器（D3D11、D3D12） | 12 KB 以内 |
| `TiltView`、`MirrorView` | 5 KB、2 KB 以内 |
| 一张 400 × 300 的卡片歪着画（1.5 倍，集成显卡） | 比平着多 0.2 毫秒以内 |

## 6. 测试

- `matrix` 是单位阵时和普通图层逐像素一样（误差 1 级）。整数倍的 90° 转、上下翻。
- 倾斜的格子图案：和逐像素反投影的慢算法对照（误差 6 级以内，边上 1 个像素除外）。
- 随机的矩阵和网：不出错、不画到外面、`w <= 0` 的裁掉。
- `lnv_mat4_from_corners`：四个角回到原处；凹的、三点一线的返回假。
- `TiltView`：随机角度下，往每个按钮看得见的中心点一下都点得到它；窗口位置；翻面时的焦点和读屏；弹出层的位置；输入法的位置；停下以后不要帧；嵌套两层；放在有 `transform` 的父级里。
- `MirrorView`：和源逐像素一样（同样大小）；源销毁、藏起来、改内容；自己套自己。
- 参考图：封面流三张卡片加一张翻到一半的，和一个倒影，一张图，五个后端。
