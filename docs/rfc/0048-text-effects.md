# RFC-0048：文字的渐变填充、描边、逐字动画和跑马灯

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-07`
- 模块：`Lunivect::Render2D`、`Lunivect::UI`

## 1. 做什么

| 要做的 | 例子 | 怎么做 |
|---|---|---|
| 渐变、图片填充的字 | 标题 | `LnvTextDrawDesc.fill`、`EffectText.textPaint` |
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

typedef struct LnvTextDrawDesc {
    uint32_t size;
    const LnvPaint *fill;            /* NULL: the colours of the layout. Coordinates are relative to the layout origin */
    const LnvPaint *outline;         /* NULL: none */
    float outline_width;             /* DIP, outside the letters; 0: none */
    LnvGlyphChangeFn change;         /* NULL: none */
    void *user;
} LnvTextDrawDesc;
LNV_INLINE LnvTextDrawDesc lnv_text_draw_desc_default(void);

LNV_API void lnv_canvas_draw_text_layout_ex(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin,
                                            const LnvTextDrawDesc *desc);   /* NULL: as lnv_canvas_draw_text_layout */
LNV_API uint32_t lnv_text_layout_piece_count(const LnvTextLayout *layout);
LNV_API bool lnv_text_layout_piece(const LnvTextLayout *layout, uint32_t index, LnvGlyphPiece *out_piece);
```

前两个函数和类型在 `render2d_text.h`，后两个和 `LnvGlyphPiece` 在 `text.h`。都是 `@stability experimental`。

- `fill`：字形先画成蒙版再上色，整段文字是一块画布，渐变横跨整段，不是每个字一份。彩色字形（emoji）保持原样。装饰线也用 `fill`，指定了颜色的除外。
- `outline`：在字的外面，画在所有字的下面，相邻的字不互相压。尖角按 `miter_limit = 2` 截断，和常见的字幕一样用圆角连接。彩色字形不描边。没有轮廓的位图字体不描边，写一条日志，只写一次。
- `change`：`offset`、`scale`、`rotation` 有不是有限数的，这一块不画。`opacity` 截到 0–1。装饰线跟着它下面的那一块走，只跟 `offset` 和 `opacity`。
- 描边和 `change` 的填充合在一起用时，先整体变形再描边、上色。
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
| `textRevealMode` | `Enum`，`type` | `type`：一块一块出现；`fade`：每一块淡入；`rise`：淡入并升起半个字高；`wipe`：按宽度扫过去 |
| `textRestColor` | `Color`，透明 | 还没出来的部分的颜色。卡拉 OK：`wipe` 加灰色 |
| `marquee` | `Bool`，`false` | 只有一行而且放不下时，循环滚动 |
| `marqueeSpeed` | `Float`，40 | DIP 每秒 |
| `marqueeGap` | `Float`，48 | 尾巴和下一遍的开头之间，DIP |

- `fade` 和 `rise`：同时在动的有 6 块，后一块比前一块晚一点，`textReveal` 到 1 时全部到位。
- `wipe`：几行的时候一行扫完再扫下一行，每一行用的比例按它的宽度；从右到左的段从右边扫。
- 占的大小和 `textReveal` 无关，文字不会一边出来一边换行。读屏一直读到全部文字。
- `marquee`：先停 1.5 秒，滚一遍，再停 1.5 秒。两端各 16 DIP 渐隐，正在停的那一端不渐隐。指针停在上面、里面有选中的文字、控件 `enabled = false`、窗口没有画出来时停住。减少动画时不滚，按 `textOverflow` 省略。放得下、有几行、`fitMode` 不是 `none` 时没有作用。从右到左的文字向右滚。
- `lnv_ui_needs_frame`：正在滚时为真，停着的时候给出下一次开始的时间。
- 描边和升起会画到控件外面，控件的重画范围要算上。

不做：沿路径排的字、三维的字、每一块自己的模糊、可变字体的轴按块变化。`change` 里可以自己算出波浪、抖动这类效果，指南里给两个例子。

## 4. 代价

- 不用的程序：0。`Text` 和 `render2d` 的旧函数不变大。
- `lnv_canvas_draw_text_layout_ex` 和 `lnv_text_layout_piece`：4 KB；`EffectText`：5 KB。
- 200 个字，`Release`，GPU：填充多一层图层，描边不超过 0.5 毫秒，`change` 不超过 0.1 毫秒（不算回调本身）。描边每帧重做，不建缓存。
- 不分配内存（图层的池除外）。

## 5. 测试

`fill` 用纯色时和直接用那个颜色画的差不超过 1；`change` 什么都不改时逐像素一样；拆块的用例：连字 `ffi`、阿拉伯文、天城文、带肤色的 emoji、组合附加符、CRLF。五个后端的参考图：渐变标题、描边字幕（中文和拉丁）、`rise` 和 `wipe` 到一半、跑马灯两端渐隐。跑马灯用假时钟检查停和滚的时间。模糊测试：`fuzz_text_layout` 里加上取每一块，检查不重叠、不漏、不越界。
