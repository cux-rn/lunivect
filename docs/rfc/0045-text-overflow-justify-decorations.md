# RFC-0045：文字的省略、两端对齐、装饰线和选中

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T5-REF-12`、`T6-FX-07` 的装饰线部分；KI-392、KI-393
- 模块：`Lunivect::Text`、`Lunivect::Render2D`、`Lunivect::UI`

## 1. 为什么

几乎每种软件都会遇到，现在做不到：

| 要做的 | 现在 |
|---|---|
| 长路径、长文件名从中间省略，留住扩展名 | 只能在末尾省略 |
| 文档、阅读器的两端对齐 | `textAlign: "justify"` 写得进去，画出来是左对齐 |
| 拼写错误的波浪线，链接和会计用的双线，虚线，上划线 | 只有实线、点线、粗线；`Text` 控件连下划线都没有 |
| 选中并复制一段提示文字、错误信息、序列号 | `Text.selectable` 写得进去，没有作用（KI-392） |

不做：下划线避开字母的下伸部分（skip-ink）、分散对齐、连字符断词、竖排、按路径分隔符省略。逐字动画、描边字、渐变字另写（`T6-FX-07` 的其余部分）。

## 2. 省略的位置

```c
#define LNV_TEXT_OVERFLOW_ELLIPSIS        1u   /* "…" at the end of the last line kept */
#define LNV_TEXT_OVERFLOW_ELLIPSIS_START  2u   /* "…" at its start: what is kept is the end of the paragraph */
#define LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE 3u   /* "…" in its middle, between the start of the line and the end of the paragraph */
```

`textOverflow` 多两个值：`ellipsisStart`、`ellipsisMiddle`。什么时候省略不变：`max_lines` 不够，或者不换行时超过 `max_width`。

1. **只改被省略的那一行。** 前面的行照旧。
2. **留下什么**：`MIDDLE` 是这一行的开头和这一**段**的结尾；`START` 只有这一段的结尾。
3. **后面还有别的段落没显示时，按 `ELLIPSIS` 处理**：段落的结尾不是全文的结尾，留着它会让人以为到头了。`max_width` 是 0 时也一样。
   - 段落中间的手动换行（U+2028、VT、FF）在这里和段落的结尾一样：后面还有没显示的行，按 `ELLIPSIS` 处理。后面的行都显示时（不换行，每行各自放不下），只省略那一行自己，到它的结尾为止。（2026-12-28 补上：模糊测试发现后面那一行的字会画两遍）
4. **怎么分**（`MIDDLE`）：可用的宽度是 `max_width` 减去“…”。开头先拿到不超过一半；结尾从后往前拿剩下的；还有空，开头再接着拿。一次拿一整个字（字形簇），紧挨着“…”的空格去掉。
5. **连“…”都放不下**：和现在一样，只剩“…”。
6. **字形**：切开的两段各自重新成形，和现在句末的做法一样。成形后变宽、超出 `max_width` 的，靠近“…”的一侧再去掉一个字，直到放得下。
7. **双向文字**：留下的字保持它在全文里的级别。“…”两侧级别相同就用那个级别，不同就用段落的级别。开头、“…”、结尾合在一起排一次次序（UAX #9 L1、L2），不能各排各的。
8. **`LnvTextLine`**：`end` 是段落的结尾，`truncated` 为真。“…”那一段字形的 `text_start`、`text_end` 是被省掉的范围（`ELLIPSIS` 不变，仍是空的）。
9. **光标和选中**：被省掉的文字是一个整体，位置就在“…”上。
   - 光标落在它中间时，画在“…”的前沿；左右键一次越过它。
   - 点“…”靠前的一半得到它的开头，靠后的一半得到它的结尾。
   - 选中的范围碰到它，“…”就整个亮起来。复制得到的是全部文字，包括省掉的。

`lnv_w_*` 内部的 `overflow` 直接用 `LnvTextOverflow` 的值。`textAlign`、`fitMode` 和它一起用时不变。

## 3. 两端对齐

```c
#define LNV_TEXT_ALIGN_JUSTIFY 5u    /* lines that go on below fill max_width; the others are at the start */
```

1. **哪些行拉开**：自动换行结束的行。段落的最后一行、硬换行结束的行、带“…”的行按 `START`。`max_width` 是 0 或者不换行时整个按 `START`。
2. **在哪里拉开**，多出来的宽度平均分给这些地方：
   - 词间的空格（U+0020、U+00A0、U+1361）。连着几个空格，每个都算；行尾挂出去的和行首的（段落的缩进）不算。
   - 相邻两个字之间，只要有一个是汉字、假名或全角标点。空格的两边不再另算。
   - 有制表符的行，只算最后一个制表符后面的。
   - 看不见的字符（U+200B、U+2060 等）不算一个字：它两边的字互相算相邻，只拉开一次。
   - 不拉开拉丁字母之间，也不拉开阿拉伯文的连写。
3. **一处都没有的行**按 `START`。拉开多少没有上限。
4. **位置都在布局里**：多出来的宽度加在前一个字的步进上，所以光标、点击、选中和装饰线自然是对的。这样的行 `LnvTextLine.width` 等于 `max_width`。
5. **控件的框和量的时候不一样宽时**（KI-2101），别的对齐是整行平移，两端对齐要按框的宽度重新排版。只在宽度真的变了时做，和 `fitMode` 一样放在 `arrange`。

`Text` 和 `RichText` 都支持。

## 4. 装饰线

```c
#define LNV_TEXT_OVERLINE 0x4u

#define LNV_TEXT_DECORATION_WAVY   3u    /* what a spelling checker or a compiler marks */
#define LNV_TEXT_DECORATION_DASHED 4u
#define LNV_TEXT_DECORATION_DOUBLE 5u

/* appended to LnvTextStyle */
float decoration_thickness;      /* DIP; 0 = that of the font */
float decoration_offset;         /* DIP further away from the text: an underline goes down, an overline up; no effect on a strikethrough */

/* appended to LnvTextDecorationRect */
float thickness;                 /* DIP, of one line. `rect` holds all of the ink: both lines of DOUBLE, the whole wave of WAVY */
```

```c
/**
 * Draw the decorations of `layout` as lnv_canvas_draw_text_layout does, without the text: for a widget that draws the glyph runs itself.
 * `color` with alpha 0: the colours of the layout.
 * @return Nothing; a failure is reported by lnv_render2d_end().
 * @ownership Borrows `layout` for the call.
 * @thread same thread as the canvas
 * @stability experimental
 */
LNV_API void lnv_canvas_draw_text_decorations(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, LnvColor8 color);
```

1. **`t` 是一条线的粗细**，不细于一个物理像素。
   - `DOUBLE`：两条粗 `t` 的线，中间空 `t`，总高 `3t`。
   - `DASHED`：画 `3t`、空 `2t`。
   - `WAVY`：波高 `3t`（含线粗），波长 `6t`，光滑的曲线。
   - 下划线从现在的位置往下长，上划线从字体的 `ascent` 往上长，删除线以现在的位置为中心。
2. **相位按行的左边算**，不按每段字形：一个词分成几段时，波浪和虚线是接着的。
3. 一行里相邻的、样子相同的合成一条，和现在一样。
4. **画法只有一份**：`lnv_canvas_draw_text_layout`、`widget_common.c`、`widget_rich_text.c` 现在各有一份，都改成叫上面的函数。`RichText` 里的点线现在画成实线，这样顺带修好。实线、点线、粗线画出来的像素不变。
5. **波浪线不带新的着色器进来**：一段线是一条描边的路径，一篇文档里几百个错词仍是几个批次。每条线最多 4096 段，超过时波长放大，和点线的做法一样。原来写的是 `lnv_canvas_stroke_curves`，它会给每个带文字的程序加 61 KB（2026-12-28 改）。路径画得慢，见 KI-2241。
   - **2027-01-02 修订（KI-2241）**：`lnv_canvas_draw_text_layout` 和 `lnv_canvas_draw_text_decorations` 画的波浪线改成从字形图集里取：按那一行的左边把波浪切成 256 列一页，每页算一次放进图集，一段线是一到几个四边形。键是线宽、第几页、行的左边和波的中线的像素小数部分（1/32 像素）。同一行的各段取自同一页，接起来和整条线相同；按整像素滚动时不重算。画笔是渐变的、画布转过角度、线宽不到 1 像素或超过 16 像素时仍是描边的路径；界面控件里普通文字（`Text` 一类）的装饰线也仍是路径，不用它们的程序不带这段代码。路径把曲线压成直线，容差 0.25 像素，图集里的没有这个误差，所以两种画法在波峰处最多差约 0.2 像素。
6. `lnv_text_layout_create` 照旧检查：未知的位、未知的样式、非有限或负的粗细、非有限的偏移都是 `LNV_ERR_INVALID_ARGUMENT`。

`Text` 的新属性：`textDecoration`（Flags：`underline`、`strikethrough`、`overline`）、`textDecorationStyle`（Enum，顺序同上面的常量）、`textDecorationColor`（Color，默认透明：用文字的颜色）。都能绑定；颜色变化只重画。

`LnvTextStyle` 变大：1.0 之前允许（`DECISIONS.md` 2026-12-14），同一个 PR 更新 `specs/abi-1.0.json` 和 `docs/migration/0.x-to-1.0.md`。用 `memset` 或默认函数起头的代码重新编译就行。

## 5. 可以选中的 `Text`

`selectable` 真的起作用。`RichText` 现在只能拖选和用 `Shift` 加左右键延长，这次把常用的一起补上，两个控件一样：

1. 鼠标：拖选；双击选词，三击选段，按住接着拖按词、按段延长；`Shift` 加点击延长。光标是 I 形。
2. 键盘：`Ctrl/Cmd+C` 复制，`Ctrl/Cmd+A` 全选；`Shift` 加左右、上下、`Home`、`End` 延长，`Shift+Ctrl` 按词。移动用 `lnv_text_layout_move`，按看到的方向走。
3. 能得到焦点，但**不在 `Tab` 的次序里**：满屏文字不该让人按几十次 `Tab`。`RichText` 已经是这样。
4. **什么时候取消**：焦点到了同一个窗口的别的控件上，或者文字变了。窗口失去激活、弹出菜单时留着，不然右键菜单里的“复制”没有东西可复制。绑定推来同样的文字不算变。
5. 触摸和 `TextField`、`TextArea` 现在有的一样；它们没有的（例如选中的手柄），这里也不加。
6. 应用自己放的右键菜单要能复制：加一个公共函数，`Text`、`RichText` 都能用。

```c
/**
 * What is selected in a selectable Text or RichText, in bytes of its plain text; start_byte == end_byte: nothing.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_range`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also for a node of another class), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_text_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);

/**
 * Select text in a Text or RichText, as lnv_text_area_set_selection does in a TextArea: {0, UINT32_MAX} is all of it.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (beyond the text, within a character, start after end, another class),
 *         LNV_ERR_PRECONDITION (not `selectable`, or layout/draw), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_text_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);

/**
 * Put what is selected on the clipboard, as Ctrl+C does. If that is nothing, the clipboard stays as it is.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (another class), LNV_ERR_UNSUPPORTED (the host has no clipboard),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_text_copy_selection(LnvUi *ui, LnvNode node);
```

7. `Text` 也有事件 `onSelectionChange`，和 `RichText` 的是同一个。
8. 读屏：角色不变（文字），补上选中范围和文字单位的回调，用 `RichText` 的那一套。
9. **代码只有一份**：选中、复制、按键、画高亮放进 `src/ui/widgets/text_select.c`，两个控件都用。不同的地方（链接、布局和纯文本从哪里取）由调用的一方给。
10. `selectable` 为假时没有额外的内存：状态在第一次用到时才分配。
11. `Text` 放在按钮、列表行里也能设 `selectable`，这时按下由 `Text` 拿走，行不会被选中。写进属性说明。

一起修 KI-393：`RichText` 跟随 `fontFamily`、`fontWeight`、`fontStyle` 和 `lang`。

## 6. 代价

- 不用的程序，内存和每帧的工作不变。`LnvTextStyle` 多 8 字节，`LnvTextDecorationRect` 多 4 字节。
- 代码（MSVC `/O2` 的 `.text`）：`src/text` 最多多 5 KB，装饰线最多多 2 KB（三份合成一份以后），选中最多多 4 KB（`RichText` 里原来的搬出来以后算净增）。
- 省略从中间：一行只多扫一遍，不因文字长而多次成形。64 KiB 的一行不慢于现在句末省略的 1.5 倍。

## 7. 测试

1. 省略：三种位置 × 换行方式 × `max_lines` × 从左到右、从右到左、混排；拉丁、中文、阿拉伯、表情、组合符号。检查：放得下、不切开字形簇、开头和结尾确实是原文的、“…”只有一个。随机文字和随机宽度与一份照规则写的简单模型比较。
2. 规则 3（后面还有段落）、`max_width` 为 0、连“…”都放不下、全是空格、只有一个字。
3. 光标、点击、左右键、选中矩形：每个位置来回一次，省掉的范围是一个整体。
4. 两端对齐：右边对齐到 `max_width`（误差 0.01 DIP）；最后一行、硬换行、制表符、一个长单词；中英混排；阿拉伯文不断开；光标和选中在拉开的地方是对的；框变窄、变宽后重新排。
5. 装饰线：六种样子 × 三种位置，粗细和偏移；分成几段的词，波浪是连着的；1.0、1.25、2.0 倍；旧的三种和改之前逐像素相同。
6. `Text` 和 `RichText`：上面的每一种选法、双向、取消的时机、省略后复制得到全文、在事件里销毁控件；三个新函数的每种返回值。`RichText` 原来的用例全过，只有失去焦点后取消选中的可以改。
7. `fuzz_text_layout` 随机取新的省略、对齐和装饰；检查布局的宽度和光标不越界。
8. 内存不够：每一次分配都失败一遍，旧的布局还在。
9. 参考图一张 `ui_text_overflow_justify_deco`，五个后端。
