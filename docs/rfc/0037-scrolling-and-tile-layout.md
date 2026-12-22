# RFC-0037 · 滚动：平滑滚轮、触控板、滚动条样式，以及 `ListView` 的网格排列

- **状态**：Draft（2026-12-23，Claude）
- **任务**：`T5-OPUS-G`；§3 同时是 `T7-TOUCH-01` 中触控惯性滑行的基础
- **关联文档**：`RFC-0011`（UI 核心）、`RFC-0014` §三（`ListView`）、`RFC-0025` §8.3（触控惯性）、`KI-311`、`KI-312`

---

## 1. 现状

对照 Qt 6 和 Opus 播放器（现在用 Qt 写成）逐项核对代码后：

1. **没有网格**。封面墙只能自己在 `ListView` 的一行里放几个封面，列数变化时整个模型要重新切分，键盘导航和选择也要重写。
2. **滚轮一格跳 48 DIP**，中间没有过渡。
3. **分不清滚轮和触控板**。`LnvPointerEventData` 只有 `wheel_x/y`。给触控板加平滑会拖泥带水，给滚轮不加平滑会一跳一跳，所以必须能区分。
4. **macOS 触控板方向相反、速度约为应有的 5 倍**（`KI-311`，读代码得出，没有在 Mac 上验证）。
5. **Windows 设置里的“一次滚动多少行”不起作用**（`KI-312`）。
6. **`ScrollView` 没有滚动条**。`ListView`、`TreeView`、`TableView` 有，都是占 8 DIP 的一种样式。
7. **内容不能滚到悬浮栏下面**。毛玻璃播放栏盖在列表上时，最后几行永远被挡住；给列表加 `padding` 会缩小可见区域，玻璃后面就没有内容可以模糊。

## 2. 滚轮事件

```c
typedef uint32_t LnvWheelFlags;
#define LNV_WHEEL_PRECISE 0x1u /* a touchpad or a wheel without notches: follow `wheel_dip` directly */

    /* LnvPointerEventData, WHEEL only: */
    float         wheel_x, wheel_y;  /* notches; positive = the content moves left / down */
    LnvVec2       wheel_dip;         /* the same distance in DIP, with the speed the user chose in the system */
    LnvWheelFlags wheel_flags;
```

- **方向以系统送来的为准**。用户打开“自然滚动”时系统已经换过方向，框架不再翻转。删掉 `backend_sdl3.c` 里按 `SDL_MOUSEWHEEL_FLIPPED` 取反的代码。
- **`wheel_dip`**：
  - 滚轮：格数 × 系统行数 × 16 DIP。Windows 读 `SPI_GETWHEELSCROLLLINES` 和 `SPI_GETWHEELSCROLLCHARS`，设置改变时更新；其他系统按 3 行。默认仍是 48 DIP。
  - Windows 选“一次滚动一个屏幕”时，值为窗口高度；控件把单次滚动限制在自己可见高度的 90%。
  - 触控板：手指移动的距离。macOS 用 `scrollingDeltaX/Y` 的原值（SDL 乘过 0.1，要乘回来）。
- **判定 `PRECISE`**：macOS 用 `hasPreciseScrollingDeltas`；Windows 上增量不是 120 的整数倍即是；Linux 上增量不是整数即是。Wayland 的 `axis_source` SDL 不提供，用同一条规则。
- 系统自己发送的惯性滚动按普通的 `PRECISE` 事件处理，框架不再加惯性。

所有控件改用 `wheel_dip`，删掉各处自己写的 48。

## 3. 统一的滚动运动

现在每个可滚动控件自己改 `scrollOffset`。改为 `src/ui/ui_scroll.c` 里的一个内部模块，由 `ScrollView`、`ListView`、`TreeView`、`TableView`、`PropertyGrid`、`TextArea`、`Menu` 共用：

| 输入 | 运动 |
|---|---|
| 滚轮一格 | 目标位置加上 `wheel_dip`，画面沿弹簧追上去；连续滚动时速度不中断 |
| `PRECISE` | 直接移动，不加任何过渡 |
| 拖动滚动条、键盘、`scroll_to(animate = false)` | 直接到位，并停止正在进行的运动 |
| `scroll_to(animate = true)`、`scroll_into_view(animate = true)` | 同一条弹簧，速度连续 |
| 触摸松手 | `RFC-0025` §8.3 的惯性滑行（由 `T7-TOUCH-01` 实现，接口在这里留好） |

- **弹簧**：临界阻尼，响应时间 0.18 s，用解析解计算，60 Hz 和 144 Hz 下走同一条轨迹。临界阻尼不会冲过目标，所以不会越界。
- **属性 `smoothScroll`**（`Bool`，默认 `false`，内置主题的类型样式设为 `true`）加在上述控件上。系统开启“减弱动态效果”时不生效。
- 滚动到头时滚轮事件继续交给外层，与现在相同。判断依据是**目标位置**，不是画面当前位置；否则画面还在动时，事件会漏给外层。
- `onScroll` 每帧最多一次，参数是这一帧实际的位移。
- 直接写 `scrollOffset` 属性会停止运动，并且不发 `onScroll`，与现在相同。
- 每帧不分配内存。停稳后不再请求新帧。

## 4. 滚动条

`ScrollView` 补上滚动条，遵守已有的 `scrollX` / `scrollY`（`none`、`auto`、`always`）。所有可滚动控件增加：

- **`scrollBarStyle`**（`Enum`：`classic`、`overlay`，默认 `classic`）
  - `classic`：现在的样式，占 8 DIP。
  - `overlay`：不占位置，画在内容上面。滑块宽 5 DIP，指针靠近时变为 8 DIP；滚动或指针移入时出现，停止 0.7 s 后淡出。可以拖动，热区比滑块宽 4 DIP。
- 点击滑块以外的轨道翻一页，按住连续翻，到指针处停下。`Shift` + 点击直接跳到该处。
- 从右往左排版时竖滚动条仍在右侧，与现有控件一致。
- 颜色用主题的 `color.scrollbar.thumb`、`color.scrollbar.track`；没有定义时用现在的 `color.borderStrong`、`color.surfaceSubtle`。
- 读屏软件通过控件自己的滚动接口操作，不另外暴露滚动条节点。

## 5. 内容边距

所有可滚动控件增加 **`contentInsets`**（`Thickness`，默认 0）：

- 可滚动范围在四边各加长这么多，**可见区域和裁剪不变**。封面因此能滚到悬浮播放栏后面，被玻璃模糊；滚到底时最后一行停在播放栏上方。
- `scroll_to_index`、键盘导航和 `scroll_into_view` 把边距部分当作看不见的区域。
- 滚动条轨道避开边距。

## 6. 网格

不新增控件，给 `ListView` 加三个属性。虚拟化、回收池、选择、滚动锚定都按“行”工作，网格只是一行里有多个项，另写一个控件要重复约 2000 行代码。

| 属性 | 类型，默认 | 说明 |
|---|---|---|
| `minTileExtent` | `Float`，0 | 大于 0 时按网格排列。列数 = `max(1, floor((宽 + crossGap) / (minTileExtent + crossGap)))`，每列平分剩余宽度 |
| `crossGap` | `Float`，0 | 列间距；行间距仍是 `gap` |
| `tileAspect` | `Float`，0 | 项的高度 = 项的宽度 × `tileAspect` + `itemExtent`。封面墙用 1，`itemExtent` 填两行文字的高度 |

- **高度**：`itemExtent` 或 `tileAspect` 大于 0 时所有行等高，位置用算术得出，一百万项也不占按行的内存。两者都为 0 时，行高取该行最高的一项，用现有的 Fenwick 树，按行计。
- **宽度变化**：列数改变时，以首个可见项为锚点保持位置。不重新绑定仍然可见的项。
- **键盘**：左右移动一项，上下移动一行，`PageUp` / `PageDown` 按整行翻页；从右往左排版时左右互换。末行不满时，向下移到最后一项。
- **选择**：`Shift` 按编号连续选取，与资源管理器一致。`multiple` 模式下的框选不在本文范围。
- **分组标题**：不支持。需要时另提修订。
- **读屏软件**：角色仍是列表，`pos_in_set` 与 `set_size` 按项计。
- 委托和模型的接口不变，已有的列表设置一个属性就能变成网格。

## 7. 兼容性

- `wheel_x/y` 的含义在 macOS 和 Wayland 的自然滚动下改变；其他情况不变。依赖旧方向的应用只有在这两种情况下受影响，而旧方向是错的。
- 新属性默认值保持现在的外观；换用内置主题后滚轮变平滑。
- `LnvPointerEventData` 在 `experimental` 期内增加字段。

## 8. 备选方案

- **平滑滚动作为可选附件（Opus 的 `WheelScroller`）**：每个列表都要记得加，漏掉一处手感就不一致。
- **单独的 `GridView` 控件**：见 §6。
- **滚轮不分设备，全部加平滑**：触控板会有约 0.1 s 的拖尾，跟手感明显变差。

## 9. 测试

1. 事件：伪造 SDL 滚轮事件，检查三个系统的方向、`wheel_dip`、`PRECISE`；Windows 行数取 1、3、10 和整屏。
2. 弹簧：60、144 Hz 和不均匀的帧时间下，同一时刻的位置误差小于 0.1 DIP；连续 5 格时速度没有断点；不越界。
3. 传递：内层到头后外层开始滚动；内层画面还在动时外层不动。
4. 滚动条：两种样式的 Golden 图（浅色、深色、从右往左、150%）；拖动、翻页、淡出时刻。停稳后 `lnv_ui_needs_frame` 为假。
5. 边距：滚到底时最后一项的位置；键盘移动不会把焦点项留在边距里。
6. 网格：一百万项滚动 200 帧，分配次数为 0；改变宽度时首个可见项不动；键盘在首行、末行和不满的末行；可变高度。
7. 性能：封面墙 4K 全屏滚动，UI 线程每帧不超过 `01-budget.md` 的预算。

## 10. 实现顺序

1. 修 `KI-311`、`KI-312`，加 `wheel_dip` 和 `PRECISE`。
2. `ui_scroll.c`、`smoothScroll`、`ScrollView` 的滚动条、`overlay` 样式、`contentInsets`。
3. 网格。

每步一个 PR。

## 11. 未决问题

macOS 部分没有机器可以手动确认手感。先用伪造的事件测试，发布前在真机上验收。
