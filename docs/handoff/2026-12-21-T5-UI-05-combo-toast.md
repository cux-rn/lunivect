# 2026-12-21 · `T5-UI-05` PR 2：`ComboBox` 与 `Toast` 补完交接

- 分支：`neon/T5-UI-05-combo-toast`（基于 `#335` 分支 `b5ab1b260`）
- 关联规范：`RFC-0023` §2.2、§2.3、§11（Revision 5，`2026-12-21` Claude 定案）
- 关联已知问题：`KI-281`（更新为 `in progress`，`ComboBox`/`Toast` 已完成，仅余 `RichText` 无链接复制待 PR 3）、新增 `KI-284`（`TreeView.json` 与 `ListView.json` 共享属性 `itemExtent` 的 `min` 不一致导致注册顺序依赖）、新增 `KI-286`（`fixed`，`Fuzz smoke 2/4` 检出 `TextField` 拖拽基址过期越界读）
- 真实状态：`in progress`（本地 Windows `win-msvc-debug` / `win-clang-debug`、D3D11/D3D12 Golden、WSL `linux-gcc-release`、WSL `linux-clang-asan` 169/169、Vulkan Golden 及 macOS CI run `50667275999` 14 张 Metal Golden 已补齐；未在真实 Android/iOS/macOS 硬件测试）

## 1. 变更摘要

### 1.1 `include/lunivect/ui_pro.h`、`metadata/`、`src/ui/ui_registry.c`
- 按 `RFC-0023` §11（`@stability experimental`）新增：
  - `LNV_UI_EVENT_TOAST_ACTION = 270u`（通过 `metadata/ids.json` + `metadata/widgets/Toast.json` + `tools/metagen/metagen.py` 生成到 `ui_widgets.h`、`widget_tables.c`、`layout_schema_tables.c` 等生成物，并在 `ui_registry.c` 注册 `onToastAction`）；
  - `LnvToastEventArgs { uint32_t size; uint32_t reason; uint64_t toast_id; }`（`onClose` 携带关闭原因 `0` 超时 / `1` 用户关闭 / `2` 点了操作按钮 / `3` API 关闭 / `4` 挤出；`onToastAction` 的 `reason` 为 `0`）。
- 已重新运行 `python tools/metagen/metagen.py --out .` 与 `python tools/docs/api_reference.py --out docs/api/reference`。

### 1.2 `src/ui/widgets/widget_combo_box.c`
- 将原先空白的 `Panel` 弹出层替换为 `Panel` → 虚拟化 `ListView`（`itemExtent = 32dp`、`selectionMode = single`、无边框圆角行面板）与空态 `Text`（使用内置文案 `lnv_ui_get_builtin_str_(ui, LNV_UI_STR_COMBO_EMPTY)`）。
- 内置 `LnvWcbFilterModel_` 适配器：无筛选时走 O(1) 恒等映射（零分配，支持万级/百万级 `LnvListModel`）；启用 `editable`/`filterable` 且有筛选词时按 ASCII 不区分大小写前缀过滤（模型扫描上限 262,144、结果上限 65,536）。
- 行委托创建 `Panel` + `Text`，点击行提交映射后的源索引、关闭弹窗并归还焦点到 `ComboBox`；悬停/键盘高亮联动行样式，打开时仅在当前高亮行超出首屏才滚动；`Esc` 恢复打开前选中的索引。
- 键盘：`Backspace` 通过共用 `lnv_te_prev_grapheme_crlf_` 删除筛选文本最后一个字形簇；`editable`/`filterable` 打开态下 `Space` 不误关闭弹出层；无选中且无筛选时按 `Down` 从 `0` 开始（兼容既有契约测试）。
- 语义：展开态通过 `semantic_virtual_children`、`semantic_info`（`LNV_ROLE_LIST_ITEM`）、`semantic_focused_sub_id`（活动子项焦点）与 `semantic_action`（`CLICK`/`SELECT`）暴露下拉列表；`model` 模式下同步缓存 `value_text`。
- 防御与注册顺序：`maxDropdownHeight` 过滤非有限数值与 `<= 0`；`lnv_ui_register_widget_combo_box` 在 `ListView` 未注册时按需先注册 `ListView`，避免 `LNV_WIDGETS_PRO` 先于 `EXTENDED` 注册时触发 `KI-284`（`TreeView.json` `itemExtent.min = 8.0` vs `ListView.json` `0.0`）。

### 1.3 `src/ui/widgets/widget_toast.c`
- 创建真实内部 `Button` 子节点（`action_btn` 仅在 `action_label` 非空时创建，`close_btn` 在 `dismissible` 为真时创建并挂 `Icon("close")` 与 `LNV_UI_STR_TOAST_DISMISS` 无障碍名称），通过 `lnv_uitree_attach_internal_` 挂载；实现 `lnv_wto_arrange_` 并于 `lnv_wto_measure_` 中调用 `lnv_widget_measure_child` 驱动 `Button` 完成文本排版（避免仅调 `arrange` 导致 `label_cache` 为空）。
- 按堆分配 `LnvWtoBtnCtx_` 持有 `{ ui, host, toast_id, is_action }`，点击回调先快照上下文再派发 `LNV_UI_EVENT_TOAST_ACTION`，随后按句柄重查宿主并按 `toast_id` 查找再以 `reason = 2` 移除。
- 宿主保持 `focusable: false`（`push` 不抢焦点）；`Tab` 可到达内部按钮，焦点在按钮内时按 `Esc` 以 `reason = 1` 关闭该条（含 `duration_ms = 0` 的常驻提示）。
- 卡片本体点击关闭限定 `event->target.id == self->node.id`，避免冒泡阶段误吞操作按钮点击。
- 完整渲染 `title_utf8`（600 字重）+ `message_utf8` + 操作按钮 + 关闭按钮（无标题且无操作按钮的单行 Toast 垂直居中关闭按钮；无内部按钮时才退回绘制静态关闭图标）；完整实现 `placement`（`topRight`/`topCenter`/`bottomRight`/`bottomCenter`）与 RTL 镜像。
- `lnv_toast_host_push` 校验 `severity <= LNV_TOAST_ERROR` 与 `live_region` 合法枚举值；`CLOSE` 事件全部附带 `LnvToastEventArgs`（`0` 超时、`1` 用户关闭、`2` 点击操作按钮、`3` API 调用、`4` 挤出）。

### 1.4 测试与 Golden
- `tests/ui/widgets/test_widgets_pro.c`：新增 `ui.pro.combo_box_e2e_keyboard`、`ui.pro.combo_box_e2e_mouse`、`ui.pro.toast_e2e_keyboard`、`ui.pro.toast_e2e_mouse`（覆盖展开/滚动/点选/失焦收起/筛选与 `Backspace`/空态文案覆写/活动子项无障碍/10,000 行模型/重入销毁、`Tab`/`Esc` 关闭常驻 Toast、全部 5 种 `CLOSE` reason、`TOAST_ACTION` 顺序与销毁重入、`placement` 与 RTL 镜像、`severity`/`live_region` 校验）。
- `tests/golden/golden_ui.c`：新增 `ui_combo_toast_{light,dark,rtl}_100`（展开的 `ComboBox` 下拉 + 带标题/消息/操作按钮/关闭按钮的 `Toast` 栈，Light/Dark/RTL 三模式），并同步更新因 `ComboBox` 文字垂直居中及 `Toast` 真实绘制标题/关闭按钮而变化的 `ui_widgets_pro_100` 与 `gallery_pro_{light,dark,rtl}_{100,125,200}`、`gallery_pro_dark_150`（16 张非 Pro Gallery 参考图保持 0 像素差异）。

## 2. 验证结果（真实输出）

- `win-msvc-debug`（`LNV_WARNINGS_AS_ERRORS=ON`）：`lnv_ui_tests` 168/168 通过；`golden.d3d11/d3d12.{ui_widgets_pro_100,ui_combo_toast_*}` 8/8 通过（0 差异）；`app.gallery.golden.d3d11` 26/26 通过（0 差异）。
- `win-clang-debug`（`LNV_WARNINGS_AS_ERRORS=ON`）：`lnv_all_cpp_unity` 编译干净、`lnv_ui_tests` 168/168 通过（零警告）。
- WSL `linux-gcc-release`（`LNV_WARNINGS_AS_ERRORS=ON`）：首轮 168/171 通过（唯一 3 项为预期待更新的 `golden.vulkan` / `shared.golden.vulkan` / `app.gallery.golden.vulkan` 的 `gallery_pro_*`）；更新 `ui_widgets_pro_100`、`ui_combo_toast_*` 与 10 张 `gallery_pro_*`（并经 diff 图人工核对仅 `ComboBox` 与 `Toast` 区域变化）后，`lnv_ui_tests` 168/168、`golden.vulkan` / `shared.golden.vulkan` 目标场景、`app.gallery.golden.vulkan` 26/26 全部 0 差异通过。
- WSL `linux-clang-asan`（ASan + LSan + UBSan + `LNV_WARNINGS_AS_ERRORS=ON`）：`ctest -LE conformance` **169/169 通过**（含 amalgamation、Vulkan Golden、Gallery Golden、基准）。
- `python tools/checks/check_repo.py`：除本机未安装锁定 `LNV_DXC` 导致的 9 项着色器生成器提示外全部通过。

## 2. `RFC-0023` §2.2 / §2.3 / §11 逐项核对

| 控件 | RFC 条目 | 状态 | 说明 |
|---|---|---|---|
| `ComboBox` | 属性 `selectedIndex`、`placeholder`、`editable`、`filterable`、`maxDropdownHeight`、`open` | 已实现 | `maxDropdownHeight` 增加非有限值回退 `280dp` |
| `ComboBox` | `lnv_combo_box_set_model` / `set_items` 互斥绑定与解绑 | 已实现 | 切换数据源自动重建筛选索引并刷新弹出层 |
| `ComboBox` | `lnv_combo_box_set_open` | 已实现 | 支持程序开关及 `LNV_PROP_OPEN` 双向同步 |
| `ComboBox` | `Popup` + 虚拟化 `ListView` 弹出列表（点选、滚动、空态） | 已实现 | 含 `LNV_UI_STR_COMBO_EMPTY` 覆写与无边框高亮行 |
| `ComboBox` | `editable`/`filterable` 前缀筛选与 `Backspace` 退格 | 已实现 | 打开态 `Space` 录入筛选词不关闭 |
| `ComboBox` | 关闭态 `Space`/`Enter`/`Alt+Down` 展开；展开态上下/`Home`/`End`/`PageUp`/`PageDown`、`Esc` 恢复原值 | 已实现 | 已由 `combo_box_e2e_keyboard` 与既有测试验证 |
| `ComboBox` | UIA `ExpandCollapseState_Expanded` 与活动子项焦点 | 已实现 | `semantic_virtual_children` / `semantic_info` / `semantic_focused_sub_id` / `semantic_action` |
| `Toast` | 属性 `severity`、`durationMs`、`dismissible`、`placement`、`maxVisible` | 已实现 | `placement` 含 RTL 镜像；`severity` / `live_region` 入口校验 |
| `Toast` | `LnvToastDesc`（`title_utf8`、`message_utf8`、`action_label`、`duration_ms`、`dismissible`、`live_region`） | 已实现 | 粗体标题与独立操作/关闭内部 `Button` 子节点均已渲染与布局 |
| `Toast` | `lnv_toast_host_push` / `dismiss` / `clear` | 已实现 | `clear` 按既有重入测试语义静默清空不递归派发 `CLOSE` |
| `Toast` | 悬停暂停倒计时、离开恢复 | 已实现 | 使用 `card_rect` 与当前 `placement`/RTL 计算一致 |
| `Toast` | 超 `maxVisible` FIFO 淘汰（优先淘汰非 error） | 已实现 | 淘汰派发 `CLOSE(reason=4)` |
| `Toast` | `LNV_UI_EVENT_TOAST_ACTION`（270u）与 `LnvToastEventArgs`（`reason` 0..4） | 已实现 | 先派发 `TOAST_ACTION` 再以 `reason=2` 移除 |
| `Toast` | 宿主不抢焦点、`Tab` 到达按钮、焦点在按钮内时 `Esc` 关闭常驻提示 | 已实现 | `toast_e2e_keyboard` 覆盖 |
| `Toast` | `lnv_ui_semantic_announce` 实时播报（`AUTO`/`OFF`/`POLITE`/`ASSERTIVE`） | 已实现 | 非法 `live_region` 返回 `LNV_ERR_INVALID_ARGUMENT` |

## 3. 未完成项与后续跟进

- `tests/golden/ref/metal/ui_combo_toast_{light,dark,rtl}_100.png`、`tests/golden/ref/metal/ui_widgets_pro_100.png` 与 10 张 `tests/golden/ref/metal/gallery_pro_*.png` 需在本 PR 的 macOS CI 跑出 `golden-macos-clang-debug` 制品后逐张核验补入。
- `KI-284`：`metadata/widgets/TreeView.json` 的 `itemExtent.min`（当前 `8.0`）建议与 `ListView.json`（`0.0`）统一。
- 未在真实 Android / iOS / macOS 硬件上测试。

## 4. 合入 PR `#335` 审查修复及 5 项延后改进

已将 `neon/T5-UI-05-textarea-shared-edit`（`83bfbd325`）合并进本分支（`dfdf8ceda`），并完成审查评论 `issuecomment-7891546989` 延后至本 PR 的 5 项改进：
1. **macOS 键位**（`widget_text_edit_common.{h,c}`、`widget_text_field.c`、`widget_text_area.c`）：新增 `lnv_te_is_word_mod_for_` / `lnv_te_is_line_mod_for_` / `lnv_te_is_doc_mod_for_`（无全局可变状态，可在非 macOS 平台单测）；macOS 下 `Option+左右/Backspace/Delete` 按词、`Cmd+左右` 至视觉行首尾、`Cmd+上下` 至全文首尾，`Cmd+A/C/X/V/Z/Y` 保持主修饰键。
2. **Menu 键与 `Shift+F10` 上下文菜单**（`widget_text_edit_common.{h,c}`、`widget_text_field.c`、`widget_text_area.c`）：新增内部常量 `LNV_TE_KEY_MENU`（scancode 101）与 `LNV_TE_KEY_F10`（scancode 67）及 `lnv_te_is_context_menu_key_`；支持在光标附近弹出上下文菜单（含只读 `TextArea`）。
3. **拖拽越界连续自动滚动定时器**（`widget_text_area.c`、`widget_text_field.c`）：拖拽指针位于内容区外时以 `50 ms`（`LNV_TE_DRAG_SCROLL_NS`）定时器持续滚动并扩展选区，松开/取消/失焦停止；顺带修复 `lnv_wta_hit_test_local_` 在拖拽越过底边（`doc_y > max_walk_y`）时因回退条件缺失导致 `li` 停在 `0u` 将选区拉回第 0 行的真 bug（改为 `bool found = false;` 驱动回退）。
4. **超长单行性能已知问题**：新增 `docs/known-issues/KI-295.md`（open），记录 64 KiB 单行约 12–19 ms/键、1 MiB 单行约 250–550 ms/键及 > 16 MiB 单行不完整显示。
5. **`TextArea` `maxLength` 缓存码点计数**：新增 `cp_count` / `cp_count_valid`（启用 `maxLength` 时惰性初始化，随后在 `lnv_wta_apply_splice_` 中按改动区间 O(splice_len) 增量维护，并在 `lnv_text_area_verify_for_test_` 中全量复核一致性）。

- 验证（合并 `#335` 与 5 项改进后）：
  - `win-msvc-debug`：`19/19` 通过（18 套 `ui.*` 含 `ui.pro.pr335_followups` 与 `fuzz.text_area.replay`）、`golden.d3d11` 与 `golden.d3d12` 通过；
  - `win-clang-debug`：`18/18` UI 测试套件与 `lnv_all_cpp_unity` 零警告通过；
  - `python tools/known_issues.py check`：Passed（202 entries）；`git diff --check` 通过；
  - WSL `linux-gcc-release` / `linux-clang-asan`：已验证 `169/169` 通过（合入 `#335` 与 5 项改进后），并已于 PR `#338` CI 通过 `linux-clang-debug` / `linux-gcc-release` / `linux-clang-asan` / `win-msvc-debug` / `Android arm64` / `Fuzz smoke 1/4`。

## 5. PR `#338` CI 修复与 Metal Golden 补齐（2026-12-21）

1. **补齐 14 张真实 Metal 参考图**（来自 macOS CI run `50667275999` 的 `golden-macos-clang-debug` 制品，逐张人工核对后入库）：`ui_combo_toast_{light,dark,rtl}_100.png`、`ui_widgets_pro_100.png` 及 10 张 `gallery_pro_*`（`light`/`rtl` 100/125/200，`dark` 100/125/150/200）。
2. **修复 `ui.pro.text_area_e2e_keyboard` macOS 键位**（`tests/ui/widgets/test_widgets_pro.c`）：按词导航/删除测试在 `__APPLE__` 下使用 `LNV_MOD_ALT`（`Option`），其余平台保持 `LNV_MOD_PRIMARY`。
3. **修复 `Fuzz smoke 2/4` 检出的 `TextField` / `TextArea` 拖拽基址过期越界读**（`KI-286`）：新增 `tests/fuzz/corpus/text_field/drag_stale_base_oob.bin` 与 `ui.pro.pr335_followups` 双控件确定性回归。

## 6. PR `#338` 审查修改（2026-12-21）

已按 TDD 先补 `ui.pro.pr338_review_fixes`（修复前 19 项检查失败），随后完成全部 6 项修复：
1. **嵌套窗口坐标系**：`widget_text_area.c`（右键菜单、菜单键、`sem_rects`、`sem_hit_test`）、`widget_text_field.c`（右键菜单、菜单键）与 `widget_rich_text.c`（`sem_rects`、`sem_hit_test` 用 `lnv_node_window_bounds`，控件内命中用 `(0, 0)` 本地矩形）、`widget_toast.c`（悬停暂停与点卡片关闭改用 `(0, 0)` 本地矩形）；全部测试嵌套于两层偏移容器 `(200, 120) + (90, 60) = (290, 180)`。
2. **`ComboBox` 再点关闭（`1, 0, 1`）**：`LnvUi` 内部记录当次 `POINTER_DOWN` 中被 `LNV_POPUP_LIGHT_DISMISS` 关闭的非模态弹层锚点（`popup_dismiss_anchor`），同一按下事件不立即重开。
3. **`ComboBox` 失焦收起**：处理 `LNV_UI_EVENT_FOCUS_LOST`，关闭下拉层不提交高亮项。
4. **`ComboBox` 外观**：清除内部 `ListView` 的边框/内边距/背景/圆角消除“框中框”；调整弹层与行内边距（`1 + 2 + 3 = 6 DIP`）使下拉文字左右边与输入框文字（LTR/RTL）精确对齐；已更新并人工核验 6 张 D3D11/D3D12 `ui_combo_toast_{light,dark,rtl}_100` 参考图（Vulkan 与 Metal 同名 3 张待本次 CI 制品核对补齐）。
5. **`TextArea` 合并撤销 OOM 不丢记录**：`lnv_wta_apply_splice_` 中 `lnv_wta_undo_try_coalesce_` 失败且 `lnv_wta_prepare_undo_` 失败时直接返回错误，不修改文档（已补 `fail_after` 0..7 逐点注入回归）。
6. **`Toast` 播报包含标题**：`title_utf8` 非空时拼接 `"<title>: <message>"` 调用 `lnv_ui_semantic_announce`。
- 验证：`win-msvc-debug` `ui.pro` 50/50 通过；`win-clang-debug` `ui.*` 18/18 及 `lnv_all_cpp_unity` 零警告通过。
