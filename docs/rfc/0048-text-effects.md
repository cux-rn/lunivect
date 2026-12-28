# RFC-0048：文字的渐变填充、描边、逐字动画和跑马灯

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-07`
- 模块：`Lunivect::Render2D`、`Lunivect::UI`

## 1. 做什么

| 要做的 | 例子 | 怎么做 |
|---|---|---|
| 渐变填充的字 | 标题 | `LnvTextDrawDesc.fill`、`EffectText.textPaint` |
| 里面是图片、图案的字 | 海报 | `LnvTextDrawDesc.paint` |
| 描边的字 | 字幕、海报 | `outline_width`、`EffectText.textOutlineWidth` |
| 一个字一个字地动 | 打字、逐字升起、波浪 | `LnvGlyphChangeFn`、`EffectText.textReveal` |
| 按进度扫过去换颜色 | 卡拉 OK 歌词 | `textRevealMode = "wipe"` |
| 太长时循环滚动 | 播放器的歌名 | `EffectText.marquee` |

阴影和发光不用新接口：控件的 `filter` 已经按内容的形状投影。

普通的 `Text` 不变，也不多占体积：画法在单独的文件里，控件是另一个类 `EffectText`，不登记就不链接。

## 2. 画布

```c
/* One piece of text that moves as a whole (§2.1). */
typedef struct LnvGlyphPiece {
    uint32_t index;                  /* 0, 1, 2 … in reading order, over the whole layout */
    uint32_t count;                  /* of all pieces */
    uint32_t line;
    size_t text_start, text_end;     /* bytes */
    LnvRect box;                     /* DIP, relative to the layout origin: advance by line height */
} LnvGlyphPiece;

typedef struct LnvGlyphChange {      /* set to "as it is" before each call */
    LnvVec2 offset;                  /* DIP */
    LnvVec2 scale;                   /* about the centre of the box; 1, 1 */
    float rotation;                  /* radians, about the centre of the box */
    float opacity;                   /* 0..1 */
} LnvGlyphChange;

/* Called while drawing, once per piece: no allocation, no call on the canvas. */
typedef void (*LnvGlyphChangeFn)(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change);

/* Paints `area`, or as much of it as shall be seen; the letters are cut out of that. (0, 0) is the layout origin. */
typedef void (*LnvTextPaintFn)(void *user, LnvCanvas *canvas, LnvRect area);

typedef struct LnvTextDrawDesc {
    uint32_t size;
    const LnvPaint *fill;            /* NULL: the colours of the layout. Coordinates are relative to the layout origin */
    LnvTextPaintFn paint;            /* instead of `fill`; NULL: none */
    const LnvPaint *outline;         /* NULL: none */
    float outline_width;             /* DIP, outside the letters; 0: none */
    LnvGlyphChangeFn change;         /* NULL: none */
    void *user;                      /* of both functions */
} LnvTextDrawDesc;
LNV_INLINE LnvTextDrawDesc lnv_text_draw_desc_default(void);

LNV_API void lnv_canvas_draw_text_layout_ex(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin,
                                            const LnvTextDrawDesc *desc);   /* NULL: as lnv_canvas_draw_text_layout */
LNV_API uint32_t lnv_text_layout_piece_count(const LnvTextLayout *layout);
LNV_API bool lnv_text_layout_piece(const LnvTextLayout *layout, uint32_t index, LnvGlyphPiece *out_piece);
```

前两个函数和类型在 `render2d_text.h`，后两个和 `LnvGlyphPiece` 在 `text.h`。都是 `@stability experimental`。

- `fill`：整段文字是一块画布，渐变横跨整段，不是每个字一份。彩色字形（emoji）保持原样。装饰线也用 `fill`，指定了颜色的除外。单色时和直接用那个颜色画一样，不开图层；渐变要两层：先把渐变铺满，再在另一层里把字从满的一层里抠掉，最后用剩下的去擦渐变。只用每个程序都有的画法，不带来新的着色器。
- `paint`：图片、图案、几个渐变叠起来，由应用自己画，字从画出来的东西里抠。`fill` 不收图案：收了的话，只画渐变字的程序也会带上图案的着色器（137 KB）。压栈和弹栈对不上时记下 `LNV_ERR_PRECONDITION`。
- `outline`：骑在字的边上，向外 `outline_width`，向里也是这么宽，画在所有字的下面，所以不透明的字只露出外面一半，相邻的字也不互相压。转角是圆的。半透明时，两个字的描边重叠的地方不会叠深。字不是不透明的，里面那一半会透出来。彩色字形不描边。
- 描边和字形一样存在图集里：第一次用到时按轮廓算出每个像素到边的距离，以后和普通文字一样画。字大于 256 像素、描边宽于 64 像素、图集放不下时，直接描路径。没有轮廓的位图字体不描边。
- `change`：`offset`、`scale`、`rotation` 有不是有限数的，或者移到一千万 DIP 以外，这一块不画。`opacity` 截到 0–1。装饰线跟着它下面的那一块走，只跟 `offset` 和 `opacity`；空格下面的那一段跟左边的一块走，走法相同的几段是一整条。
- 缩放或旋转的块按 1.41 倍一档取图再缩放：字长大的过程中不是每帧都换一张新图。
- 外面有 `lnv_canvas_push_blend` 或者整体半透明时，描边和字先合成再混合，描边不会从字里透出来。
- `size` 不对、`outline_width` 是负数或不是有限数：记下 `LNV_ERR_INVALID_ARGUMENT`，不画。

### 2.1 一块是什么

一块是不能拆开的最小一段：一个字素簇；一个连字盖住几个字素簇时，这几个是一块。字母连着写的文字（阿拉伯、叙利亚、蒙古、曼德、恩科、罗兴亚等 `Joining_Type` 是 D 或 L、R 的）和印度系文字，两个空白之间是一块，拆开就写错了。空白不算一块，`index` 不为它加一。

## 3. 控件 `EffectText`

从 `Text` 派生，`Text` 的属性都有，选中和复制也一样。`lnv_ui_register_widget_effect_text(ui)` 登记。它不在 `LNV_WIDGETS_PRO` 里，和 `Calendar`、`FontPicker` 一样：登记了才占体积。

| 属性 | 类型，默认 | 意思 |
|---|---|---|
| `textPaint` | `Brush`，空 | 填充；空是 `color` |
| `textOutlineWidth` | `Float`，0 | DIP，可以做动画 |
| `textOutlineColor` | `Color`，`#000000` | 可以做动画 |
| `textReveal` | `Float`，1 | 已经出来的比例，0–1，可以做动画 |
| `textRevealMode` | `Enum`，`type` | `type`：一块一块出现；`fade`：每一块淡入；`rise`：淡入并升起半个字高；`wipe`：一块接一块扫过去 |
| `textRestColor` | `Color`，透明 | 还没出来的部分的颜色。卡拉 OK：`wipe` 加灰色 |
| `marquee` | `Bool`，`false` | 只有一行而且放不下时，循环滚动 |
| `marqueeSpeed` | `Float`，40 | DIP 每秒 |
| `marqueeGap` | `Float`，48 | 尾巴和下一遍的开头之间，DIP |

- `fade` 和 `rise`：同时在动的有 6 块，后一块比前一块晚一点，`textReveal` 到 1 时全部到位。
- `wipe`：每一块用的比例按它的宽度，空格不占；几行的时候一行扫完再扫下一行；从右到左的块从右边扫。描边不变色，两边共用一份。
- 占的大小和 `textReveal` 无关，文字不会一边出来一边换行。读屏一直读到全部文字。
- `marquee`：先停 1.5 秒，滚一遍，再停 1.5 秒。两端各 16 DIP 渐隐，正在停的那一端不渐隐。指针停在上面、控件 `enabled = false`、窗口没有画出来时停住，之后从停的地方接着走。换了文字就从头开始。减少动画时、`selectable = true` 时不滚，按 `textOverflow` 省略：选字的时候字不能跑。放得下、有几行、`fitMode` 不是 `none` 时没有作用。从右到左的文字向右滚。
- `lnv_ui_needs_frame`：正在滚时为真，停着的时候给出下一次开始的时间。
- 描边和升起会画到控件外面，控件的重画范围要算上。

不做：沿路径排的字、三维的字、每一块自己的模糊、可变字体的轴按块变化。`change` 里可以自己算出波浪、抖动这类效果，指南里给两个例子。

## 4. 代价

体积是 2026-12-28 用 MSVC Release 链接整个程序量的，速度是同一天在台式机的显卡上用 `bench-render2d-styles` 量的（D3D11，200 个 32 DIP 的字，每帧录制和提交的 CPU 时间）。

- 不用的程序：除了 `glyph.c` 里多的几百字节，什么都不多。`render2d.unused_styles` 和 `ui.unused_styles` 看着链接表：前者是画普通文字的程序，后者是登记了全部内置控件的程序。
- 登记 `EffectText`：24 KB，其中拆块 5 KB、画法 12 KB、控件 7 KB。原来定的 9 KB 没有做到，超出的主要是描边存图、混合和半透明时不穿帮、按块画装饰线。只用画布函数：17 KB。

| 画什么 | 毫秒 |
|---|---|
| 普通文字 | 0.05 |
| 每一块问一次 `change` | 多 0.05 |
| 渐变 | 多 0.02 |
| 描边 | 多 0.03 |
| 半透明的描边 | 多 0.05 |
| 每一块都在放大和旋转 | 多 0.1 |
| 5000 个字的一行，每一块问一次 | 1.8（普通文字 0.7） |

- 描边第一次用到一个字时要算一张图，几十微秒，以后不再算。每帧都描路径的话，200 个字要 11.8 毫秒。
- 稳定以后不分配内存。

## 5. 测试

`fill` 用纯色时和直接用那个颜色画的逐像素一样，不开图层；`change` 什么都不改时、每一块移得一样远时也逐像素一样；描边和直接描路径的对照（大小、宽度、缩放各几种，图集放不下时也对照）；拆块的用例：连字 `ffi`、阿拉伯文、天城文、带肤色的 emoji、组合附加符、CRLF。五个后端的参考图 `ui_text_effects_dark_125`：渐变标题、描边字幕、四种出现方式各到一半、两行居中的 `wipe`、跑马灯两端渐隐。跑马灯用假时钟检查停和滚的时间。模糊测试：`fuzz_text_layout` 里加上取每一块，检查不重叠、不漏、不越界。

## 6. 模块之间共用的内部头文件

- `src/text/text_pieces.h`：一次走完所有的块，连同每一块的字形在哪里。公共函数 `lnv_text_layout_piece` 每次从头数，画一行就成了 O(块²)。`Render2D` 和 `UI` 用。
- `src/render2d/text_draw_ex.h`：把描边和字分两遍画。逐字出现时，已经出来的和还没出来的是两次调用，描边要在两边所有字的下面。`UI` 用。
