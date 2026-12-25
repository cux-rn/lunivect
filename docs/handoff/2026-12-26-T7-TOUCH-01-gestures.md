# 交接：T7-TOUCH-01 · 触摸滚动、惯性和多指手势（RFC-0025 §8）

- **日期**：2026-12-26
- **分支**：`claude/T7-TOUCH-01-gestures`（从 `main` 的 `32fa310b9` 开，已并入到 #498）
- **状态**：implemented (untested on Android、iOS、macOS 的真实触摸屏和触控板)，等独立审查
- **作者**：Claude

## 现在的样子

- 手指在 `ScrollView`、`ListView`（含网格、横向）、`TreeView`、`TableView`、`PropertyGrid`、`TextArea`、长菜单里拖动就滚动，松手滑行，到头弹回。应用不用写代码。
- 小于 48 × 48 DIP 的控件，手指落在旁边也算。
- 每个控件都有 `onPinch`、`onRotate`、`onSwipe`。桌面触控板的捏合也发 `onPinch`（macOS、Wayland、X11）。
- 没有传 `theme_options` 的 `LnvApp` 在 Android、iOS 上用 `LNV_DENSITY_COMFORTABLE`。
- 鼠标和笔没有变。

| 文件 | 内容 |
|---|---|
| `src/ui/ui_touch.c` | 新文件：等着的按下、拖动归谁、热区、速度、捏合和旋转、触控板 |
| `src/ui/ui_scroll.c` | 手指带着的滚动、滑行、越界和回弹；和滚轮共用一个运动 |
| `src/ui/ui_events.c` | 触摸的按下、移动、松开、取消接到上面 |
| `src/ui/ui_registry.c`、各控件 | 类的钩子 `touch_part`：控件里哪一块要手指，沿哪个方向 |
| `src/platform/backend_sdl3.c` | `SDL_EVENT_PINCH_*`；macOS 报增量，其他平台报总量，在这里统一 |

规则都写在 RFC-0025 §8 每一小节的“实现时定”里，包括各控件对拖动的反应的表。

## 需要知道的

- **按下要等**：外面有能滚动的容器时，手指按下只显示按下态，松开、停住 500 ms 或者沿控件自己的方向移动时才告诉控件。不等的话，每次滚动都会选行、弹出 `ComboBox`、改 `Slider`，焦点还会弹出软键盘。
- **等不等由应用决定**：节点写了 `onPointerDown`，或者是自定义类，就照旧马上收到；手指开始滚动时它收到 `onPointerCancel`。要留住这次拖动，捕获指针，或在 `onDragStart` 里设 `handled`。
- **`scrollOffset` 一直合法**，越界只影响画在哪里，不发 `onScroll`。自己画内容、又用 `ui_scroll.c` 的新控件要在画的时候加上 `lnv_uiscroll_over_`。
- **速度是松手前 100 ms 的平均**。100 ms 之内先往一边、再往另一边甩，滑行会比看上去慢。
- **传了 `theme_options` 的应用在手机上仍是它写的密度**，默认值是 `LNV_DENSITY_REGULAR`。
- **和换位置（`canReorder`）的分工**：手指停住 500 ms 拿起行或标签；先移动就是滚动；刚把滑行按停的手指不会拿起。拖放期间只有拖放在边上滚动：原来正在滚动的另一根手指停下（并入 #498 时查出并修了）。
- **`Viewport3D` 还没有**（RFC-0031 §9），所以它对手势的反应没有做。
- **`CommandPalette` 自己滚动**，没有接到 `ui_scroll.c` 上，没有惯性。

## 登记的问题

- **KI-2140**（以前就有）：软键盘把整棵树推上去时，事件的 `position.y` 没有减去推上去的高度，按坐标工作的控件会偏。
- **KI-2141**：`TabView` 放不下的标签条不能用手指拖动，只能点箭头。
- **KI-2142**：Windows 触控板没有捏合；旋转和轻扫哪个平台都没有。SDL 不提供。

## 测试

@@RESULTS@@
