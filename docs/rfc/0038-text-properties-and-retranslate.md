# RFC-0038 · 文本属性补齐：字距、OpenType 特性、自动缩字号，以及运行时切换语言

- **状态**：Accepted（2026-12-23，Claude，负责人授权决定技术方向）
- **任务**：`T5-OPUS-N`
- **关联文档**：`RFC-0015`（Layout v1）、`include/lunivect/text.h`、`metadata/widgets/`

---

## 1. 动机

重写音乐播放器 Opus 时缺这几样（它在 Qt 里都用到了）：

- 标题和歌词用**字距**，数字用**等宽数字**（`tnum`），免得时间跳动。文本引擎已经支持 `letter_spacing` 和 `features`，控件上没有属性。
- 桌面歌词、环形歌词**放不下时自动缩小字号**，而不是截断。
- **切换语言**后，已经显示的界面要换成新语言。现在 `tr()` 只在创建和绑定的模型变化时求值，只能把整个界面拆掉重建，焦点、滚动位置和输入到一半的内容都会丢。

## 2. 属性

全部是可选的：不设置时行为、内存和绘制与现在相同。标 `@stability experimental`。

### 2.1 `Control.letterSpacing`（Float，DIP，默认 0，范围 −100–100）

继承、可绑定、可动画，影响测量和绘制。含义与 `LnvTextStyle::letter_spacing` 相同：加在每个字素簇之后，连写的文字内部不加。所有用继承的 `fontSize` / `fontWeight` 画文字的控件都生效，包括 `TextInput`、`TextArea` 和 `RichText`；光标、选区和点击位置与画出来的一致。

### 2.2 `Control.fontFeatures`（String，默认空）

继承、可绑定，影响测量和绘制。写法：`"tnum"`、`"tnum, ss01=2, liga=0"`。

- 逗号分隔，空格忽略。每一项是 4 个字符的特性名（字母或数字），后面可以有 `=` 和 0–65535 的整数，省略时是 1。最多 16 项，同名的以后面的为准。
- 写错时：布局文件里的字面量由编译器报错；运行时设置返回 `LNV_ERR_INVALID_ARGUMENT`，保留原来的值；绑定求出来的错误值走 `on_eval_error`。
- 子控件设置它时整个替换继承来的值，不合并。

### 2.3 `Text.fitMode`（Enum：`none` / `width` / `both`，默认 `none`）和 `Text.minFontSize`（Float，默认 8，至少 1）

在排好的框里放不下时缩小字号，最小到 `minFontSize`，最大是 `fontSize`；从不放大。

- `width`：只按显式换行分行，不自动折行。取所有行都不超过框宽的最大字号。
- `both`：按 `textWrap` 折行。取宽和高都放得下、并且没有超过 `maxLines` 的最大字号。
- 缩到最小仍放不下时，按 `textOverflow` 截断。`minFontSize` 大于 `fontSize` 时不缩。
- **测量不受影响**：想要的大小总是按 `fontSize` 算。否则“放不下就缩小、缩小后框又变小”会来回变化。
- 字号取 0.5 DIP 的倍数，免得框在变大变小时每一帧都生成新的字形。结果缓存到文字、样式或框改变为止；没变化的帧不重新排版。
- 选区、点击位置和无障碍的文字矩形都按缩小后的排版算。

## 3. 切换语言

```c
/**
 * Evaluates everything in `inst` that contains `tr` again, for example after the application has loaded another
 * language: properties with a fixed key, bindings, and the items of `Repeat` and `when`. Nothing else changes: nodes,
 * focus, scroll positions, selections and what the user has typed stay as they are.
 * A property whose evaluation fails keeps its text, and `on_eval_error` is called; the others go on.
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_PRECONDITION (called
 *         from a callback of `inst`, or it is being destroyed).
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_instance_retranslate(LnvLayoutInstance *inst);
```

- 应用先换好自己的语言表，再对每个实例调用一次。之后新建的 `Repeat` 项自然用新的语言。
- 只重新求值含有 `tr` 的表达式，不重新求值别的绑定，所以不会触发无关的过渡动画。
- 应用在创建之后直接改过的属性，与 `lnv_layout_instance_set_model` 的处理相同。
- 语言变了文字方向也可能变：方向由应用用现有的接口设置，不在这里处理。
- 内置控件自己的文案（右键菜单等）属于 `T5-UI-05`，不在这里处理。

## 4. 不做的

- `wordSpacing`：Opus 没有用到，引擎也不支持。
- 逐字动画、描边、渐变文字：属于 `T6-FX-07`。
- `fitMode` 用在输入框上。

## 5. 测试

1. 字距：测量宽度等于没有字距的宽度加上簇数乘以字距；`TextInput` 里点击每个字符之间的位置，光标落在画出来的位置；从右往左的文字、连写的文字、emoji 组合各一例。
2. 特性：`tnum` 打开后每个数字等宽；写错的各种情况；继承和替换。
3. 缩字号：`width`、`both` 各在刚好放得下、差 1 像素、缩到最小仍放不下时；测量大小不变；没变化的帧不重新排版（用计数验证）；框来回变化时字号不抖动。
4. 切换语言：固定键、带参数、`Repeat`、`when`、嵌套组件；焦点、滚动、输入到一半的文字和选区不变；`resolve_tr` 失败、内存不足（逐个分配点）、在回调里调用。
5. Golden：字距、`tnum`、缩字号各一张（Windows、Linux；macOS 随下一次完整运行补）。
6. 性能：没有用这些属性时，`lnv_ui` 的基准和体积不变（`tools/bench/size_diff.py`，超过 2 KB 要说明原因）。

## 6. 未决问题

无。实现中发现与现实冲突的地方，先写测试，再修订本文。
