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
- **KI-2143**（以前就有）：Linux 上事件的时间戳慢慢偏离 `lnv_time_now_ns()`，因为 SDL 用的是另一个时钟；长时间运行之后长按会提前或推迟。`conformance.platform.event_translation` 因此偶尔失败。
- **KI-2144**（以前就有）：两个互相锚定的弹出层让界面不停地请求新帧。
- **KI-2145**：触控板捏合中途关掉弹出层，它的上一层会收到没有 `BEGIN` 的 `UPDATE` 或 `CANCEL`。

## 审查之后改的

| 问题 | 改法 | 用例 |
|---|---|---|
| 手指改去滚动或捏合时，控件在 `onPointerCancel` 里放开指针，滚动停住、捏合取消（`Slider`、文字框、分隔条、按下时捕获的画布都会） | 给控件发取消的那一段时间里，它放开指针不影响滚动和捏合 | `ui.touch.controls_let_go` |
| 回弹中的内容被按停以后，按着的控件被删掉，或者是第 17 根手指：内容停在界外 | 清记录之前先放手 | `ui.touch.stopped_beyond_the_end` |
| 手指按着时滚轮或 `lnv_scroll_view_scroll_to` 已经接管，手指一抬起就停在半路 | 已经被接管就不动它 | `ui.touch.lifted_while_others_scroll` |
| `LnvPinchEventArgs` 的说明只提到节点外面的滚动 | 里面的也会停，写明 | — |

另外补了 3 条用例（`custom_widget_at_once`、`more_axes`、`no_swipe_no_click`）。审查者在 Linux（ASan+UBSan）上跑过 1.17 万轮随机程序，没有崩溃、内存错误和泄漏；只用鼠标和笔时和 `main` 完全相同。

## 测试

新的一组 `ui.touch.` 51 条，另有 `platform.host.pinch_scale`、`conformance.platform.pinch_on_a_touchpad`。

都在并入 #498 之后的代码上跑：

- **Windows（MSVC）**：Debug 整个编过（含指南里的例子、合并成一个文件的版本），D3D11、D3D12 的 `ui_` 图各 63 张不变。Release 的 `ui.` 1103 条、`layout.` 三个程序 115 条，0 个失败。Debug 的 `ui.` 1103 条，0 个失败。
- **Linux（Clang，ASan+UBSan+LSan）**：`ui.` 1103 条、`layout.` 四个程序 128 条、`platform.host.` 45 条，0 个失败；虚拟显示上的捏合 1 条通过。
- **GCC 发布配置**：整个编过，没有警告；`ui.` 1103 条、`layout.` 128 条（2 条因为没有装逗号小数的语言环境而跳过）、`platform.host.` 45 条，Vulkan、GLES3 的 `ui_` 图各 63 张不变。
- **单文件版**：GCC 和 Clang 各编过。改过的 C 文件用 NDK 的 clang（C17、C++17）和 clang-cl 检查过。
- **随机程序**（不在仓库里；手指、触控板、鼠标、笔、按键，在每种回调里随机销毁、改模型、换属性，开着 ASan+UBSan）：并入后共 45 000 轮，其中 21 000 轮以列表、树、标签页的换位置为主。没有崩溃和内存错误。一轮停不下来，是 KI-2144。
- **鼠标和笔**：9600 轮的事件和属性与 `main` 逐个相同。故意让鼠标的悬停、点击各变一点，这个比较都能发现。
- **故意改坏**新代码 250 处（能编译的、位置或改法不同的），剩 18 处没有测试发现；逐个看过，是等价的改法、防御性的检查，或者从别处搬来的旧代码。

macOS CI 在 `bc8d9352c`（审查之前）上，Debug 265 条、Release 276 条全部通过；审查之后的修改没有在 macOS 上跑。

没有测过：Android、iOS，真的触摸屏和触控板，读屏打开时的手势。手感（速度、阈值、回弹）只和公式比过，没有人用手指试过。

## 体积

`hello-ui.exe`（Release）从 4 937 728 字节到 4 965 376 字节，**多 27 648 字节**，超过任务定的 8 KB。都是每个应用都会带上的代码：

| 部分 | 字节 |
|---|---|
| `ui_touch.c`：等着的按下、拖动归谁、速度 | 9 096 |
| `ui_touch.c`：捏合、旋转、轻扫、触控板 | 4 388 |
| `ui_touch.c`：48 DIP 热区 | 3 300 |
| 各控件的部件钩子和越界绘制，软键盘避让，登记钩子 | 3 648 |
| `ui_scroll.c`：滑行、橡皮筋、回弹 | 3 208 |
| `ui_events.c`：接到上面，补发按下 | 2 068 |
| SDL 捏合 | 620 |
| 函数表（`.pdata`）、导入表、对齐 | 1 320 |

已经做了不内联（省 2 KB）。整个 `ui_touch.c` 按体积优化（`/O1`）还能省约 2 KB。再要小，只能把捏合和旋转做成要登记才链接的部分。
