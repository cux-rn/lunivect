# 交接：第 15–17 批 · 文字增强（RFC-0045）、控件动效（RFC-0046）与绑定/布局/事件/工作台接口收口

- **日期**：2026-12-28
- **分支**：`neon/T5-REF-12-text`（已快进合入 `origin/claude/rv-batch15` 后补齐三批文档）
- **作者**：Neon（Claude 审查与合入）
- **状态**：`implemented (untested on macOS, Android, iOS)`

---

## 1. 第 15 批：文字的省略、两端对齐、装饰线和选中（`T5-REF-12`、`T6-FX-07` 装饰线部分，`RFC-0045`）

- **省略位置（§2）**：`LNV_TEXT_OVERFLOW_ELLIPSIS_START`（2）、`LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE`（3），布局语言同步支持 `ellipsisStart`、`ellipsisMiddle`。单遍扫描不切字形簇，跨段或 `max_width == 0` 退回句末省略；双向文字合并一次 L1/L2 重排；被省掉的范围在光标、命中与选区上作为一个整体落在 `"…"` 上，复制得到完整原文。
- **两端对齐（§3）**：`LNV_TEXT_ALIGN_JUSTIFY`（5），`Text` 与 `RichText` 均支持；仅对自动换行的非末行拉开词间空格与汉字/假名/全角标点间距，不拉开拉丁字母和阿拉伯文连写；控件框宽度变化时在 `arrange` 重新排版。
- **装饰线扩展（§4）**：`LNV_TEXT_OVERLINE`（`0x4u`）、`LNV_TEXT_DECORATION_{WAVY,DASHED,DOUBLE}`（3–5）、`LnvTextStyle::{decoration_thickness,decoration_offset}`（+8 B）、`LnvTextDecorationRect::thickness`（+4 B），新增公共函数 `lnv_canvas_draw_text_decorations` 并统一 `lnv_canvas_draw_text_layout`、`widget_common.c` 与 `widget_rich_text.c` 三份装饰线绘制；波浪线整段描成一条路径（KI-2241：比直线慢），相位按行左对齐连续；`Text` 新增属性 `textDecoration`（187）、`textDecorationColor`（188）、`textDecorationStyle`（189），仅改颜色只重画。
- **可选择 `Text` 与共用选中核心（§5，`KI-392`、`KI-393`）**：将选中、复制、键盘导航、高亮绘制与无障碍文本接口抽入共用实现 `src/ui/widgets/text_select.c`，`Text` 与 `RichText` 共享；新增 `lnv_ui_text_get_selection`、`lnv_ui_text_set_selection`、`lnv_ui_text_copy_selection`；`RichText` 继承 `fontFamily`、`fontWeight`、`fontStyle` 与 `lang`（`KI-393` fixed）。
- **参考图与模糊测试**：新增 `ui_text_overflow_justify_deco` 场景，扩展 `fuzz_text_layout` 覆盖新省略/对齐/装饰与边界检查。

---

## 2. 第 16 批：控件的入场、退场、移动与共享元素（`T6-FX-10` 动效部分，`RFC-0046`）

- **按需链接与公共接口**：新增 `lnv_ui_enable_motion(ui)`、`lnv_ui_finish_motion(ui)` 及 `Control` 9 项属性：`enterMotion`（200）、`exitMotion`（201）、`moveMotion`（202）、`motionId`（203）、`motionDuration`（204）、`motionDistance`（205）、`motionScale`（206）、`motionBounce`（207）、`motionStagger`（208）。未调用 `lnv_ui_enable_motion` 时仅校验/保存属性并在首次 `update` 记一条警告，动效引擎（`src/ui/ui_motion.c`）通过函数表按需链接，不启用不进二进制。
- **入场、退场、移动与共享元素**：
  - 入场/退场支持 `fade`/`up`/`down`/`left`/`right`/`scale`/`appear`、父节点 `motionStagger`（上限 20 份），覆盖节点增删（含 `when`/`Repeat`）、`visibility`、弹出层、`TabView`/`DockSpace` 切页与 `ToolBar`/`StatusBar` 溢出项；
  - 退场保持销毁契约不变：`lnv_node_destroy` 返回时句柄失效、焦点/事件/绑定/弹出层全部断开，`lnv_uitree_strip_node_` 对自定义控件及持应用数据的内置控件立即调用 `fini` 并释放状态，对其余内置控件经 `LnvUiClassHooks_.leave` 放掉外部引用后保留绘制状态至退场结束再回收；
  - `moveMotion` 使用连续速度的弹簧重设目标（含尺寸变化与换父节点）；`motionId` 同名共享元素在同一视口同次更新中画于视口最顶层从旧框飞至新框。
- **减少动画与样式过渡修订（§7）**：`reduced_motion` 下入场/退场仅留 `fade`（≤150 ms），位移/缩放/`moveMotion`/`motionId` 立即到位；同步修订 `RFC-0011` §8，样式 `transition` 在减少动画时保留 `Color`/`Brush`/`opacity` 过渡，其余属性立即到位。
- **性能与预算决定**：
  - 10,000 节点 / 1,000 活跃动效 Release 基准（`benchmarks/ui/bench_ui_motion.c`，30 帧）：`active_motion_off = 5.7874 ms` -> `active_motion_on = 5.9390 ms`（`+0.1516 ms <= 1.0 ms`）；都静止时 `static_motion_off = 5.1532 ms`、`static_motion_on = 5.6894 ms`；这个差是当时机器忙造成的，Claude 复测 10,000 个静止节点是 2.8–3.0 ms 和 2.98–3.14 ms。
  - `ui_motion.c.obj` 体积按方案 A 将 `RFC-0046` §9 预算从 `9 KB` 放宽至 `16.5 KB`（不调用 `lnv_ui_enable_motion` 的程序完全不链接它，非动效路径仅增 `776 B <= 1 KB`）。

---

## 3. 第 17 批：绑定、布局、事件、树控件、工具/无障碍（17 项 KI）与工作台接口（`RFC-0028` §8.5）

### 3.1 17 项 KI 修复（各 KI 文件状态行均已更新为 `fixed`）
- **双向绑定 5 条一致性规则（`RFC-0011` §9）**：`KI-361`（重绑先订阅、拉取校验并应用新值后再拆旧绑定，不写回旧模型）、`KI-363`（写回 `property_changed` 钳制后的当前属性值）、`KI-2002`（刷入模型值期间控件级联改动不覆盖目标绑定的待刷入新值）、`KI-2138`（模型 `set` 失败或通知改写值时下次 `update` 恢复模型值）、`KI-2165`（写回 OOM 在后续 `update` 重试，期间模型变动则放弃重试）。
- **布局与 RTL（`RFC-0011` §5.1–§5.2）**：`KI-2091`（窄于格子的 `hAlign = stretch` 在 RTL 按容器 `start` 边对齐）、`KI-2118`（RTL 下镜像 `Column` `crossAlign` 与折行/折列；子节点 `start` 随容器方向与 `mirror`，子自身 `mirror = false` 留左）、`KI-2092`（`Stack` 与 `height = fill` + `maxHeight` 基线对齐实际排列位置）、`KI-2102`（无上限轴上的 `Grid` `%` 轨道与 `Absolute` `%` 边在 `arrange` 保持 `auto`/未设）、`KI-2103`（确定 `width`/`height` 按自身夹紧尺寸测量子节点，`Grid` 测量计入轨道最小下限）。
- **事件与 `TreeView`**：`KI-2140`（`lnv_uiev_vp_to_local_` 计入根 `ime_pan_y`）、`KI-362`（从树中取下或换父节点时对按下/拖动中控件发 `POINTER_CANCEL` 与 `DRAG_END`，同步补写 `RFC-0011` §5.1）、`KI-2132`（`POINTER_UP` 分派前先清按下状态，回调内 `lnv_ui_start_drag` 返回 `LNV_ERR_PRECONDITION`）、`KI-2133`（`TreeView` `selectionMode = none` 只移焦点不选中也不发 `onSelectionChange`）、`KI-2134`（RTL 下互换 `TreeView` `Left`/`Right` 与 `Alt+Left`/`Alt+Right`）。
- **工具与无障碍**：`KI-2239`（`LNVL3001` 提示说明未提供解析器时 `uses` 文件未加载）；`KI-2240`（在头文件、迁移指南与交接中明确 `lnv_ui_semantic_info`/`lnv_ui_semantics` 借用字符串生命周期，并完成 5 平台读屏桥接核查）：
  - **Windows**（`src/app/a11y_win32.cpp`）：37 处 `lnv_ui_semantic_info` 调用（14 处经 `read_textfield_value`、23 处直接调用）均在返回或下次查询前完成消费或拷贝进 `BSTR`/局部缓冲，无同时持有两份借用字符串的情况。
  - **macOS / Linux / Android / iOS**：当前均为 `src/app/a11y_stub.c`，无 `lnv_ui_semantic_info` 调用。

### 3.2 工作台公共接口补齐（`T5-WB-06`，`RFC-0028` §8.5）
- 新增 `lnv_dock_space_set_panel_title`、`lnv_dock_space_panel_title`、`lnv_dock_space_set_panel_icon`、`LnvDockPanelDesc::icon_name` 与可选尾回调 `LnvUiHostServices::set_floating_window_title`。
- 新增 3 个头文件内联默认值函数：`lnv_menu_model_item_default()`、`lnv_tool_bar_item_desc_default()`、`lnv_status_section_desc_default()`（默认 `visible = true`）。
- 指南已明确 `TabView.onTabCloseRequested` 与 `DockSpace.onPanelClose` 语义等价并均保留。

---

## 4. Release `/O2` `.text` 体积汇总（MSVC）

| 批次 | 统计项 | 实测净增 / 绝对值 | 预算 | 结论 |
|---|---|---:|---:|---|
| 第 15 批 | `src/text` | `+3,427 B` (`+3.35 KB`) | `≤ 5 KB` | PASS |
| 第 15 批 | 装饰线 3 文件合一（`glyph`+`widget_common`+`widget_rich_text`） | `-2,209 B` (`-2.16 KB`) | `≤ 2 KB` | PASS |
| 审查之后 | 整个 `hello-quad`（链接映射表，不算 GLES3） | `+15,858 B` | — | 波浪线原来用 `lnv_canvas_stroke_curves`，把它的着色器带进每个有文字的程序，实际是 `+76,706 B`；改成描边路径（KI-2241 记着它慢） |
| 第 15 批 | 选中 3 文件（扣 `widget_basic` 装饰/对齐 `+707 B` 后净增） | `+4,151 B` (`+4.05 KB`) | `≤ 4 KB` | PASS（+1.3%） |
| 第 16 批 | 非动效路径总增（`ui_motion.c` 之外） | `+776 B` (`+0.76 KB`) | `≤ 1 KB` | PASS |
| 第 16 批 | `ui_motion.c.obj`（不调用 `lnv_ui_enable_motion` 不链接） | `16,246 B` (`15.87 KB`) | `≤ 16.5 KB`（方案 A） | PASS |
| 第 17 批（合入审查前 `869937a4b`） | 第 1 组（绑定 + 布局 + 事件 + 树） | `+2,900 B` (`+2.83 KB`) | `≤ 3.00 KB` | PASS |
| 第 17 批（合入审查前 `869937a4b`） | 第 2 组（工作台 `RFC-0028` §8.5） | `+1,348 B` (`+1.32 KB`) | `≤ 1.50 KB` | PASS |

> 注：第 17 批数据量自 `origin/claude/rv-batch15` 审查重写 `ui_binding.c` 之前的 Neon 提交 `869937a4b`；快进合并后仅提交文档，未重新编译测量。

---

## 5. 验证、未测范围与待处理项

- **已验证（Claude，合并以后的整体）**：Windows Release 全部 `ui.*`（1,579 项）、`unit`、`text`、`layout`、`anim`，D3D11、D3D12、Vulkan 参考图和 Gallery；Windows ASan 的布局、事件、动画、绑定、缩放、弹出层；Linux GCC Release 和 Clang ASan+UBSan 的全部 `ui.*`（除 `ui.drag`）、`unit`、`layout`；8 个模糊测试各 90 秒；单文件版用 GCC 和 Clang 编译；体积和 `main` 比：不启用动画 +15.8 KB，`ui_motion.c` 16.3 KB。
- **Claude 审查时改的**：退场时放掉控件不再需要的东西（`LnvUiClassHooks_.leave`）、弹出层关了又开、飞着又移动、第一帧很慢、一直不画的窗口（`ui_motion.c`）；重新绑定先放好新值再拆旧的、模型给了属性装不下的值（`ui_binding.c`）；从右到左看容器的方向（`ui_layout.c`）；标题的通知里面板可能被删掉（`widget_dock_space.c`）；两端对齐里的空白、每行自己的下划线（`text`）。新加 4 个随机用例。
- **独立审查（没有参与编写的子代理）查出 7 处，都已改并有用例**：
  - 退场收拾到一半，应用在 `fini` 或 `POPUP_CLOSED` 里调用 `lnv_ui_finish_motion`：释放后使用、泄漏、`fini` 被调用两次（`ui_tree.c`、`ui_motion.c` 的 `on_exit_strip`）；推迟销毁没有内存时，退场中的节点被再拆一遍。
  - 绑定：`get` 里解除绑定后 `path` 已释放（`main` 上也有）；没有内存后重试写回，转换函数里清掉属性，字符串已释放；换绑定时回调里又绑定或改同一个属性，留下两个绑定或两边不一样。规则补在 `RFC-0011` §9 第 6、7 条。
  - 触摸：手指横拖没有人接时，手指下的控件被重建，它听到了 `DRAG_START`，听不到 `DRAG_END`（`main` 上也有；补用例时发现，`ui.touch.what_it_is_on_goes`）。
  - 时间：同一帧更新两次后下一帧来得晚，动画直接到头；界面闲了 1 秒以上，在两帧之间销毁节点，没有退场动画（`RFC-0046` §7）。
- **未测试**：macOS（及 Metal 参考图）、Android、iOS、真实屏幕阅读器（NVDA / 讲述人）听读、真实触屏与触控板，以及 `ui.drag`。
- **留待 Claude 生成**：`docs/api/reference/`、`SKILL.md`、`KNOWN_ISSUES.md`。
- **文档同步**：已更新 `CHANGELOG.md`、`docs/migration/0.x-to-1.0.md`、`docs/guides/02-render2d-and-text.md`、`docs/guides/03-ui-and-themes.md`、`docs/status/feature-matrix.md`、`docs/status/parity/qt6.md`、`TASKS.md`、`docs/rfc/0046-enter-exit-and-move.md` 与 `docs/rfc/0011-ui-core-api.md`。
