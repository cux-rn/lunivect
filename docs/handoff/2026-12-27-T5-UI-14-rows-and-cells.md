# 交接：T5-UI-14 · 盲测查出的缺口（RFC-0043 §17）

- **日期**：2026-12-27
- **分支**：`claude/T5-UI-13-widget-guide`（接在 `T5-UI-13` 后面，两项一起审；已并入 #512、#513）
- **状态**：implemented (untested on macOS、Android、iOS)，等审查
- **作者**：Claude

一个没看过源码的 AI 照指南写了十六进制查看器：十条要求都做到，1024 行（不算头文件），写了 3 个探针程序；还查出例子 `LogView` 换字号会跳走 47 万行。它卡住的地方和上一份交接里建议的四个接口，这次一起补。

## 现在的样子

| 做什么 | 用哪个 | 写在哪里 |
|---|---|---|
| 内容是等高的行：行高取成整像素，换字号、换缩放时最上面一行不动，哪几行看得见由核心说 | `LnvScrollContent.row_height`、`row_count`，`LnvScrollState` 末尾五个字段，`lnv_scroll_row_rect`、`_row_at`、`_row_in_view`、`_row_id` | §17.1，指南 7.9 |
| 读屏的行由核心做，控件只说名字和状态 | `semantic_row`、`semantic_row_action`、`semantic_focused_row` | §17.1，指南 7.11 |
| 转到第 n 行、露出光标那一行；还没有行时记着，有了再滚 | `lnv_scroll_area_reveal_row` | §17.1，指南 7.9 |
| 在 `arrange` 里说左上角是哪一点（缩放、重新折行） | `LnvScrollContent.at_x`、`at_y`、`at_row` | §17.2 |
| 内容框在整像素上，不再盖住边框 | 不用写 | §17.3 |
| 默认的背景、边框、圆角、得到焦点的边框 | 不用写 | §17.4 |
| 经典滚动条占多宽，`measure` 里也能问 | `lnv_scroll_area_bar_width` | §17.5 |
| 排一段单一样式的文字 | `lnv_widget_make_text` | §17.5 |
| 等宽字体的格子，终端、十六进制、代码用 | `lnv_glyph_grid_*`、`lnv_text_cell_width` | §17.6，指南 7.6 |
| 属性值不合要求时说出名字、值和范围 | 不用写 | §17.7 |

另外：控件重复登记时不再报错；测试宿主能按右键、按扫描码、让窗口失去焦点，并查泄漏；`examples/custom-widget/CMakeLists.txt` 只靠安装好的 SDK 就能编译，安装冒烟检查会真的编译和运行它；SDK 里文档的链接都指得到东西，指不到的让打包失败；`SKILL.md` 第 6 节分成“写应用”和“改这个仓库”两份。

## 需要知道的

- **算位置只用 `LnvScrollState.row_height`（`double`），不用格子的 `float` 高度**。把盲测的 `hex_view.c` 改用新接口时，写接口的人自己就写错了：1.5 倍、1 TB 的末尾差 2600 行。所以加了 `lnv_scroll_area_reveal_row`，指南 7.14 有一条能照抄的测试。
- **没有行时说的 `reveal_row` 盖过 `at_row`**。控件第一次 `arrange` 常会顺手写 `at_row = 0`，不该冲掉应用要看的那一行。
- **放得进给的 `area` 的内容不滚动**，哪怕取整以后视口小了一个像素。
- **读屏的行只在 `widget_scroll_area.c` 里**，`ui_semantics.c` 每处只问一句“是不是行”。没有用 `ScrollArea` 的程序多 404～688 字节，超出 0.3 KB 的预算，架构师已接受（§17.9）。
- `KI-2178`（1.5 倍时内容盖住边框）对以 `ScrollArea` 为基类的控件已修，内置控件的那一半还开着，原因写在那一条里。

## 顺带修的错误

- 粘在末尾的内容（日志）：从末尾用动画往上走不到一行，而这时又来了新的行，会被拉回末尾。随机测试在 Linux 上查出来的，`ui.rows.leave_the_end`。
- `LogView` 换字号会跳走、1.5 倍时各行不一样高：先写了会失败的测试。

## 少了多少

| | 以前 | 现在 | 不算空行和注释 |
|---|---|---|---|
| `examples/custom-widget/log_view.c` | 420 行 | 361 行 | 372 → 319 |
| 盲测的 `hex_view.c`（不在仓库里） | 1024 行 | 817 行 | 923 → 728 |

`hex_view.c` 原来的 115 项检查全过，其中两项的比较改过：一项把“在那一行”写成了 18 DIP 一行才成立的数字（格子现在是 16.67）；一项在 1.5 倍下和 `ListView` 逐帧比，`ListView` 的视口不是整像素（`KI-2178`），允许差一个像素。

## 没有接口的，要自己写

指南 7.15 如实写了：点到曲线的距离、框选、对齐和吸附、自动排布、连线绕开节点、终端控制序列的解析、画线字符拼严、折行长文字的编辑。

## 测试

本机跑的，在最后的源码上，都是 0 失败：

| 在哪里 | 跑了什么 |
|---|---|
| Windows Debug、Release 静态、Release 共享（MSVC） | 全量编译，含指南的 C 段落按 C 和 C++ 编译 |
| Windows Debug、Release 静态 | `ui.` 42 组 1303 条（有的条目在两组里）、派生类那一遍 282 条、`layout.` 160 条 |
| 三棵树 | 两个例子、`embed_ui`、`doc.*`、打包自测；共享那棵还有安装冒烟检查，它从 SDK 压缩包里拿出例子编译并运行 |
| Linux GCC 发布版、Clang ASan+UBSan+LSan | GCC 全量编译（不含 `apps/` 和基准），ASan 只编用到的目标；`ui.` 1256 条、`layout.` 160 条、两个例子 |
| Linux Clang TSan | 同样的测试；整个 `ui.` 在一个进程里跑了四次，有一次报了一处竞争，见下面 |
| 参考图 `ui_` 67 张 | D3D11、D3D12（WARP），Vulkan、GLES3（lavapipe、llvmpipe） |
| clang-cl、NDK r30 的 clang | 改过的 C 文件，只查语法和警告 |
| 单文件版 | `render2d` 和 `full` 用 clang、clang++ 查警告，`full` 用 GCC `-O3` 编译 |
| 仓库检查 | `check_repo`、`check_abi`、`known_issues`、`metagen` 和打包的测试、登记的测试 |

**行和读屏的随机测试** `ui.rows.anything`：每一步按定义重新算一遍哪几行看得见、每一行的读屏信息、按坐标找、焦点，和实现比。平时 30 个种子；本机跑过 1 万多个种子，每个 200 步。它在 Linux 上查出了上面“粘在末尾”的错误，因为同一个种子在不同编译器上原来不是同一串操作，现在是了。

**故意改坏** 709 处：621 处有测试发现，22 处编译不过，66 处没有发现。逐个看过：等价的、只影响快慢的、只在内存用完时有差别的，或由别的组管的（试验只跑 `ui.rows.`、`ui.grid.`、`ui.area.`、`ui.custom.` 四组）。留下一处真的没有测试：控件自己的部分比给的位置还多时，`lnv_uisem_parts_` 告诉它还剩几个位置。

**指南的段落**另外登记成控件跑过一遍（临时程序，不在仓库里），0 失败。

### 审查和合并前要知道的

- **`ScrollArea` 的三张参考图换了**（`ui_scroll_area_light`、`_dark`、`_contrast`）：现在有默认的背景、边框和圆角，内容在边框里面。**Metal 的三张没有换**，要用 macOS CI 产出的图；在那之前这三张在 macOS 上会失败。
- **TSan 的那一次**：一边是 lavapipe 的工作线程（在 `libgcc_s` 里），另一边是 `fontconfig` 映射文件，两边都不是我们的代码，之后三次没有再出现；按组分开跑（CI 的跑法）时 `ui.grid.` 九次都没有。`tsan.supp` 里没有为它加条目。

没有测：macOS、Android、iOS，真的读屏软件、触摸屏和输入法。
