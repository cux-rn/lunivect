# 2026-12-21 · `T5-UI-05` 可输入/可筛选 `ComboBox`（`RFC-0023` §2.2 / §11）交接

- 分支：`neon/T5-UI-05-combo-editable`（基于 PR #338 `neon/T5-UI-05-combo-toast` `68e83509a`）
- 关联规范：`RFC-0023` §2.2 / §11、`DECISIONS.md`（2026-12-21 Claude 定案，全部 `@stability experimental`）
- 关联已知问题：`KI-281` 保持 `in progress`（`ComboBox` 部分已完成；`RichText` 无链接复制随 PR #341 合入后关闭）
- 真实状态：`in progress`（Windows `win-clang-debug`、`win-msvc-debug`、D3D11/D3D12 `ui_combo_toast` Golden 与 WSL `linux-clang-asan` 全量 UI/amalgamation/C++ unity 已验证；尚未在真实 Android/iOS/macOS 硬件测试及中文输入法实机验收）

## 变更摘要

1. **文档与元数据（`@stability experimental`）**
   - `docs/rfc/0023-phase5-pro-widgets-and-uia-richtext.md`（§2.2、§11）与 `DECISIONS.md`：记录可输入/可筛选 `ComboBox` 全部定案契约。
   - `metadata/widgets/ComboBox.json`：新增可双向绑定 `text`（`String`，复用 `LNV_PROP_TEXT`，仅在 `editable` 为 `true` 时生效）；重跑 `tools/metagen/metagen.py --out .` 与 `tools/docs/api_reference.py --out docs/api/reference`。
   - `docs/known-issues/KI-281.md` 与 `docs/status/feature-matrix.md`：如实标注 `ComboBox` 已补完、`KI-281` 待 PR #341 合入后关闭。

2. **`src/ui/widgets/widget_combo_box.c` 与 `src/ui/widgets/widget_text_field.c`**
   - **内部 `TextField` 子节点（`editable` / `filterable` 模式）**：通过 `lnv_uitree_attach_internal_` 挂载无边框透明 `TextField`，完整复用光标、选区、剪贴板、IME 与撤销栈；`lnv_wcb_arrange_` 将其排布在内容区并留出 20 DIP 箭头区域（RTL 对称）；`widget_text_field.c` 在父节点为 `ComboBox` 时跳过内层焦点框，由 `ComboBox` 在外层整框绘制单一焦点框。
   - **焦点与导航**：输入模式下 `ComboBox` 自身 `tabIndex = -1` 保持单次 Tab 停靠，程序化聚焦转发给子 `TextField`；通过 `LNV_HANDLER_PREVIEW`（tunnel 阶段）先行拦截 `Alt+Down`、`Up`/`Down`/`PageUp`/`PageDown`、`Escape`、`Return`、`Tab`；子 `TextField` 内部 `CHANGE`/`VALUE_CHANGED`/`SUBMIT` 被消费不向外泄漏为 `ComboBox` 事件。
   - **提交 / 放弃语义**：
     - 打字自动展开并移动高亮而不修改 `selectedIndex`；展开期间方向键仅移高亮，收起期间方向键直接改选中项。
     - `filterable`：结果必为列表项，提交（`Enter`/`Tab`/点击）、`Esc` 或失焦后清空筛选并恢复显示选中项。
     - `editable`：选中项同步 `text`；输入文字与某项完全相同时 `selectedIndex` 指向该项，否则 `-1`；`Enter`/`Tab`/失焦提交并派发 `onChange`（`selectedIndex` 变化时先发 `onSelectionChange`）；`Esc` 恢复打开前的值与文字。支持 `editable && filterable` 同时开启。
     - 聚焦/展开/收起/失焦而未修改时零写入、零事件。
   - **只读模式**：不创建子 `TextField`，不请求系统文字输入；通过 `KEY_DOWN` 实现大小写不敏感前缀跳转（800 ms 超时重置）。
   - **布局期只读**：方向变化同步内边距移至 `prop_changed_(LNV_PROP_DIRECTION)`，不在 `arrange_` 内写属性。

3. **`src/ui/ui_events.c` / `src/ui/ui_internal.h` / `src/ui/ui_tree.c`**
   - 新增 `lnv_uiev_resync_active_ime_rect_()` 并在 `lnv_uilay_run_` 成功后调用：修复切换为输入模式或首帧布局前聚焦文本控件时，系统 IME 光标矩形停留在 `(0, 0)` 而未同步为布局后窗口坐标的问题。

4. **测试**
   - `tests/ui/widgets/test_widgets_pro.c`：
     - 按 `RFC-0023` §11 更新 `ui.pro.combo_box_items_model_popup` 与 `ui.pro.combo_box_e2e_keyboard`（展开期方向键与打字仅移高亮不提交；语义子节点包含内部 `TextField`）。
     - 新增 `ui.pro.combo_box_editable_filterable_and_ro_prefix`：嵌套两层偏移容器 `(290, 180)`，覆盖只读 `KEY_DOWN` 前缀跳转与零 IME 请求、开闭无修改零事件、`filterable` 单次 Tab 停靠/自动展开/失焦与 `Esc` 清空恢复、`editable && filterable` 自定义提交/精确匹配/箭头选定/`Esc` 撤销、双开关关闭销毁子节点恢复 `tabIndex = 0`、以及 IME 矩形窗口坐标断言。

## 验证结果

- `python tools/metagen/test_metagen.py`：`ALL METAGEN TESTS PASSED`。
- `win-clang-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：
  - `lnv_ui_tests --filter ui.`：**180 tests, 0 failed**；
  - `lnv_all_cpp_unity`：零警告通过；
  - `golden.d3d11.ui_combo_toast*`：**3/3** 通过（0/255 差异）；
  - `golden.d3d12.ui_combo_toast*`：**3/3** 通过（0/255 差异）。
- `win-msvc-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：
  - `lnv_ui_tests` 与 `lnv_all_cpp_unity` 零警告通过；
  - `lnv_ui_tests --filter ui.pro.combo_box`：**4 tests, 0 failed**。
- WSL `Lunivect-CI` `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`，`ASAN_OPTIONS=detect_leaks=1:abort_on_error=1` + `LSAN_OPTIONS` + `libvulkan_lvp.so`）：
  - `lnv_ui_tests`、`lnv_amal_full`、`lnv_amal_full_cpp`、`lnv_all_cpp_unity` 零警告编过；
  - `lnv_ui_tests --filter ui.`：**180 tests, 0 failed**（零泄漏、零 UBSan/ASan 错误）。
- `python tools/checks/check_repo.py`：除未传入匹配着色器工具链导致的 9 组着色器检查外（本 PR 未改着色器），其余全部通过。

## 未测试项

- 真实中文输入法（微软拼音/搜狗/macOS/Linux IBus）候选窗与组合态交互未实机验收。
- Android / iOS / macOS 未测试。
