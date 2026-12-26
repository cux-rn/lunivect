# 交接：T5-REF-01 第 5 个 PR 的后一半 · Windows 上把拖动交给系统（RFC-0040 §3.3、§3.4、§6.2）

- **日期**：2026-12-26
- **分支**：`claude/T5-REF-01-drag-to-system`（从 `claude/T5-REF-01-lazy-clipboard` 的 `a0784be46` 开，已并入 `main` 的 `7cc64b8eb`）
- **状态**：in progress（等审查和 CI）
- **作者**：Claude

## 现在的样子

Windows 上，调用过 `lnv_app_enable_drag_drop` 的程序不用另写代码：

- **控件里开始的拖动，鼠标离开窗口就交给系统**，可以放进自己的别的窗口、浮动窗口，也可以放进别的程序。回到自己的窗口，控件收到的还是 `local` 那个对象。上面压着别的窗口时，鼠标没出窗口也交。
- **拖动期间界面照常出帧**：插入线、边缘滚动、停留展开都在动。
- **给别的程序的内容用到时才生成**（`LnvDataOffer`）。文件要现造的（解压、下载）写 `make_files`，真的放下或粘贴时才叫它。
- **要不要删原件**只看 `remove_source`；**松在哪里**看 `outside` 和 `position`。
- 从别的程序拖文件进来时可以“移动”，由应用自己搬。来源（例如资源管理器）自己的半透明图像在我们的窗口上看得到（KI-2160）。

其他系统上控件的拖动仍留在窗口里，`lnv_platform_start_drag` 带 `offer` 或 `session` 返回 `LNV_ERR_NOT_IMPLEMENTED`。触摸和笔也留在窗口里。

| 文件 | 内容 |
|---|---|
| `src/platform/drag_out_win32.c` | 数据对象和拖动源；内容每个类型只生成一次；`make_files`；结果的判断；定时器；鼠标在哪个窗口上 |
| `src/platform/drag_out.c` | 登记、结束事件、各系统相同的部分 |
| `src/platform/platform.c` 的 `lnv_platform_drag_frame_` | “现在可以画一帧”的唯一入口，定时器和三个回调都走它 |
| `src/platform/drop_in_win32.c` | 认出自己的拖动（`session`）、优化的移动、`IDropTargetHelper` |
| `src/app/app.c` 的 `lnv_app_drag_*` | 给界面用的宿主：交给系统、取消、结束；拖动期间在里面再跑一遍主循环 |
| `src/app/drag_image.c` | 预览图：离屏画、异步读回、没好就不带图 |
| `src/ui/ui_drag.c`、`ui_drop.c` | 什么时候交出去、交不出去怎么办、结束以后告诉来源什么 |

## 会影响现有程序的

都写进了 `CHANGELOG.md`，都只在 Windows 上。

1. **`lnv_ui_start_drag` 开始的拖动会离开窗口**，`text`、`files`、`offer` 的内容别的程序读得到。只在窗口里有意义的加 `LNV_UI_DRAG_STAY_INSIDE`；列表自己的重排本来就带着。
2. **`lnv_platform_set_live_resize_callback` 的函数在拖动期间也会被调用**，只限带 `offer` 或 `session` 的拖动。
3. **别的程序正在拖东西时 `lnv_platform_start_drag` 返回 `LNV_ERR_BUSY`**，没有任何事件。以前返回 `LNV_OK`，随后是一个 `LNV_ERR_IO` 的结束事件。

`LnvDragOutEventData` 从 24 字节变成 32 字节，`LnvEvent` 仍是 72 字节。`LnvDataOffer`、`LnvDragDesc` 在末尾加字段，旧大小照旧能用。

## 需要知道的

- **测试绝不能调用真的 `DoDragDrop`。** 整个登录会话同时只能有一次拖动，自己的窗口站隔不开。写这个 PR 时一处故意改坏的代码卡在里面两次，每次 70 秒，期间用户所有的程序都拖不动东西。现在三个测试程序都链接 `tests/unit/no_drag_win32.c`，它顶替那个函数，直接返回 `E_FAIL`。
- **“指针取消”等第一个回调来了才发。** 在那之前系统还可能说“别的程序在拖”，那时指针仍归窗口，拖动留在界面里，半秒后再试。
- **资源管理器在松手之前就来要文件列表**，每次进入文件夹窗口都要。所以 `provide` 里不能解压。
- **搬文件时 `DoDragDrop` 返回的效果是 0**，要看 `Performed DropEffect` 和 `Logical Performed DropEffect`。
- **松开的位置在松开的那一刻取。** 对方可能接着复制很久的文件，鼠标早就走了。
- **拖动结束以后还有人来要内容**（实测 2.2 秒后），数据对象也可能活得比平台久。那时一律答 `DV_E_FORMATETC`。
- **拖动期间的主循环套在外层主循环里面**（`lnv_app_live_resize_`）。交换链的等待名额只有一个，外层可能已经拿走，所以里层不等；连续 100 ms 没有名额就照画。拖完以后外层要重新看一次时间，否则下一帧的时间会倒退。
- **没有 `offer`、`session` 的老程序**：没有定时器，拖动期间不出帧，和以前一样。
- 直接在控件的事件处理函数里调用 `lnv_platform_start_drag`，自己的控件仍然收不了，改不了，头文件里写明了（KI-2161）。

## 测试

拖动用例用一个函数代替 `DoDragDrop`，由它扮演系统：调用拖动源的两个方法、我们窗口的 `IDropTarget` 的四个方法，也扮演别的程序来要内容。全部在测试自己的窗口站里跑，不动鼠标和剪贴板。

| 用例 | 看什么 |
|---|---|
| `conformance.platform.clipboard_drags_out_win32` | 内容和格式；松开前要 4 次、松开后 7 次只生成一次；`make_files` 的 8 种情况和里面不能做的事；`remove_source` 的 24 种组合（含实测的数值）；自己的窗口认得出来；取消、关窗口；忙；松在哪里；定时器和三个回调；别的线程来问；结束以后、平台没有了以后再来要；没有内存 |
| `conformance.platform.clipboard_drops_win32` | 新增：优化的移动、来源的图像 |
| `conformance.platform.clipboard_offers_win32`、`platform.host.offer_makes_files` | 剪贴板上的 `make_files` |
| `conformance.app.drag.*` 14 个 | 另一个窗口、回来、别的程序、Esc、松在外面、忙、现造的文件、触摸、途中关窗口和销毁来源、浮动窗口作来源（途中也关掉它）、设备丢失、预览图、上面压着别的窗口、没有内存 |
| `ui.drag.host_is_busy`、`let_go_outside`、`files_made_late`、`files_for_the_system`、`dropped_and_gone`、`another_window_above` | 界面这一层 |

在并入 `main`（`7cc64b8eb`）以后的代码上，本机结果（CI 还没跑）：

| 在哪里 | 结果 |
|---|---|
| Windows Debug、Release | `ui.` 1176 个、`platform.host.` 66 个、`conformance.platform.clipboard*` 8 个、`conformance.app.drag.*` 14 个等，全部通过 |
| Windows，AddressSanitizer | 拖出、拖入、剪贴板的四套隔离用例，`platform.host.` 和 `conformance.app.drag.*`，没有报告。“拖完以后、平台没有了以后再来要内容”只有这里查得到 |
| Linux，ASan、UBSan、LSan | `ui.` 1176 个、`platform.host.` 69 个、布局和播放器；五个 App 用例在 Xvfb 里跑，全部通过 |
| GCC 发布配置，单文件版（GCC、Clang） | 编译没有警告，用例全部通过 |
| clang-cl、NDK 只查语法 | 这次改的文件没有新的问题。NDK 报的两个文件（`backend_sdl3.c`、`test_platform_sdl3.c`）在 `main` 上一样 |

**故意改坏**，看用例能不能发现：

| 部分 | 改坏 | 发现 | 没发现 |
|---|---|---|---|
| 平台（Windows） | 611，其中 39 处编译不过或跳过 | 434 | 138 |
| 界面 | 178 | 145 | 33 |
| App | 从 376 处里抽了 60 处 | 42 | 18 |

没发现的逐条看过。平台和界面的：有意义的补了用例，其余是等价的改动、只影响收尾，或者由别的用例发现。App 的 18 处里有 **8 处是出帧的节奏和交换链名额，隔离的桌面不显示画面，查不出来**；其余 10 处是多一层的防护、收尾或等价改动。平台和界面的数字是并入 `main` 之前的，之后没有重跑。

## 代价

Windows x64 Release，和 `main` 的 `7cc64b8eb` 比，整个程序：

- **没有用到的程序（`hello-ui`）少 9.2 KB**，拖出的代码不再进每个程序。`check_drag_zero_link.py` 新增一项检查这件事。它不算两样东西：错误信息里的函数名，和平台销毁时的清理（240 字节，一直都在）。
- **App 4.7 KB，预算 4 KB**：预览图 2.1，其余 2.6。
- KI-2160 是 1.0 KB，和预算一样。
- 打开了拖放的 `player-demo` 多 23.7 KB，其中 8.7 KB 是现有的代码第一次被用到。每一块见 RFC-0040 §12。

## 没测的

- **真的 `DoDragDrop` 配上真的程序**。负责人用探针量过系统的行为（RFC §16.2），框架本身没有用真鼠标拖过。建议合并前试：从程序拖文字、拖文件到资源管理器（同一个盘、不同的盘，按住 Ctrl、Shift），拖到自己的第二个窗口，按 Esc，松在桌面上；看插入线动不动、预览图对不对、光标卡不卡。
- 拖动期间真的一秒出多少帧。用例只确认会出帧、不超过刷新率；真的显示画面时交换链给不给名额，要在真实桌面上看。
- 拖动途中换到缩放比例不同的显示器。
- 远程桌面、以管理员身份运行的程序（系统不让普通程序往里拖）。
- X11、Wayland、macOS、Android、iOS 上只跑了各系统共用的部分。
