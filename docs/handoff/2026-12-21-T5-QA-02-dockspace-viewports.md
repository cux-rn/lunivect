# 2026-12-21 T5-QA-02 PR C：DockSpace 与多视口审查修复

分支：`neon/T5-QA-02-dockspace-viewports`（基于 `e66531ac4`）
状态：implemented (untested on Linux / macOS / Android)

## 变更范围与修复摘要

- **`34#1` / `KI-290` (`src/ui/ui_events.c`)**：`LNV_EVENT_POINTER_DOWN` 在 `lnv_uiev_update_hover_` 与 `lnv_node_focus` 返回后重新校验 `lnv_ui_viewport_exists_(ui, viewport)`、`lnv_ui_get_node_(ui, hit) != NULL` 与 `lnv_ui_node_viewport_(ui, hit) == viewport`；并将 `lnv_uiev_find_pointer_(..., true)` 延后到 `lnv_node_focus` 复验通过之后，防止回调重入销毁/迁出视口后粘滞 `LNV_STATE_PRESSED` 或写入已回收槽位。
- **`34#2` / `KI-291` (`src/ui/ui_tree.c`)**：`lnv_ui_viewport_stage_commit_` 对视口槽位 `memset` 初始化后补设 `ui->viewports[slot_idx].window_focused = true;`，与 `lnv_ui_viewport_create_` 保持一致，使 `lnv_dock_space_load_layout` 恢复的浮动窗口在焦点事件到达前或无焦点事件宿主下可立即启用 OS IME。
- **`34#3` / `KI-292` (`src/ui/ui_tree.c`)**：`lnv_node_detach` 拒绝携带 `LNV_UI_NODE_FLAG_VIEWPORT_ROOT` 的节点并返回 `LNV_ERR_PRECONDITION`，与 `lnv_uitree_check_insert_` 及 `lnv_uitree_attach_internal_` 保持一致。
- **`34#4` / `KI-293` (`src/ui/ui_events.c`)**：`lnv_node_focus` 在 `FOCUS_LOST` 返回后停用 `old_vp` IME 前增加 `ui->focused_node.id == node.id` 守卫（与后续 `FOCUS_GAINED` 守卫一致），避免 `FOCUS_LOST` 重入切焦至原视口其他文本控件后新开启的 IME 被外层误关。
- **`34#5` / `KI-293` (`src/ui/ui_tree.c`)**：`lnv_ui_viewport_detach_no_callbacks_` 清除槽位时补上 `ui->ime_session_gen++;`；`lnv_ui_viewport_finalize_detached_` 在调用 `lnv_uiev_clear_hover_after_viewport_detach_` 前校验 `ui->hovered_node` 仍处于 `detached->root` 子树内。
- **`34#6` / `KI-290` (`src/ui/ui_events.c`)**：`LNV_EVENT_POINTER_UP` 提前保存 `pointer_id`，派发完成后按 `(viewport, pointer_id)` 重查指针槽位再清理；在 `POINTER_UP` / `DRAG_END` / `CLICK` 后调用 `lnv_uiev_update_hover_` 前检查 `lnv_ui_viewport_exists_(ui, viewport)`。
- **`34#7` / `KI-294` (`src/ui/ui_tree.c`)**：`lnv_node_destroy` 的 `LNV_UI_NODE_FLAG_TEARDOWN` 标记改为每层仅保存单个游标、沿 `first_child` 下潜与 `next_sibling` 横移的零分配迭代遍历，消除 >260 直接子节点时漏标 `TEARDOWN` 的问题。
- **`34#8` / `KI-294` (`src/app/app.c`)**：在 `lnv_app_resolve_floating_placement_` 离屏/移除显示器分支确定 `target_cs` 后，先按 `max_texture_2d / target_cs`（下限 64 DIP）裁剪 `fw`/`fh`，再计算 `w_desk`/`h_desk` 与 `max_x`/`max_y`，避免超大离屏浮动窗被错误贴左/贴顶。仅改动 `lnv_app_resolve_floating_placement_` 内部。
- **`fuzz_dock_layout` 加固 (`tests/fuzz/fuzz_dock_layout.c` 与 `tests/fuzz/corpus/dock_layout/`)**：
  - 每次输入使用独立 `LnvTrackingAllocator`（挂载至 `LnvContextDesc.allocator` 与临时 `LnvStrBuf`），在回滚与销毁后校验 `live_count == 0 && live_bytes == 0` 及带尺寸释放一致性。
  - 保持原始 JSON 种子完全兼容，并新增前缀字节驱动的两种宿主模式：`0xF1 <ctl> <json>`（在 `ctl & 0x07` 次成功后拒绝 `create_floating_window`，返回 `LNV_ERR_UNSUPPORTED` 或 `LNV_ERR_OUT_OF_MEMORY` 测试部分失败回滚）与 `0xF2 <json>`（`create_floating_window == NULL` 无浮动窗口支持宿主）。
  - 新增 3 个回归种子：`11_partial_fail_rollback.bin`（`0xF1 0x01` + `09_floating_mixed.json`）、`12_no_float_host_floating.bin`（`0xF2` + `09_floating_mixed.json`）、`13_no_float_host_docked.bin`（`0xF2` + `02_nested_split.json`）。

## 回归测试（TDD 修复前 / 修复后）

新增 8 个回归测试（`tests/ui/test_ui_viewports.c`、`tests/ui/widgets/test_widgets_pro.c`、`tests/app/test_app.c`）：

| 测试名 | 修复前 (`win-msvc-debug`) | 修复后 (`win-msvc-debug` / `win-clang-debug`) |
| --- | --- | --- |
| `ui.viewports.prC_pointer_down_reentrancy` (`34#1`) | FAIL（6 checks：`ptr_down_hits=1`、粘滞 `PRESSED`、保留已销毁 `active_viewport`/指针槽位） | PASS |
| `ui.pro.dock_space_prC_restored_float_window_focused` (`34#2`) | FAIL（1 check：`hm.ime_calls == 0`） | PASS（首跑测试 JSON 含 `"active":"editor"` 致 `load_layout` 预聚焦 `tf` 后清零计数，改为 `"active":"main"` 后通过） |
| `ui.pro.dock_space_prC_detach_viewport_root_rejected` (`34#3`) | FAIL（3 checks：`lnv_node_detach` 返回 `0`、`is_fl==true`、`live_windows==1`） | PASS |
| `ui.viewports.prC_focus_lost_reentrant_ime` (`34#4`) | FAIL（2 checks：`ime_active==false`、宿主末次状态为关闭） | PASS |
| `ui.viewports.prC_detach_finalize_ime_gen_and_hover` (`34#5`) | FAIL（2 checks：`ime_session_gen` 1 vs 3、`hovered_node.id` 0 vs `main_btn.id`） | PASS |
| `ui.viewports.prC_pointer_up_reentrancy` (`34#6`) | FAIL（2 checks：复用槽位 `pointers[0]` 被误清、`hovered_node.id` 被误清） | PASS |
| `ui.viewports.prC_node_destroy_wide_fanout_teardown` (`34#7`) | FAIL（2 checks：第 275 子节点与孙节点未标 `TEARDOWN`） | PASS |
| `app.args.floating_placement_oversized_clamp` (`34#8`) | FAIL（3 checks：`desktop_x` 832 vs 1784；4500x3000 跳至 `(8, 30)` 而非 `(1784, 104)`） | PASS |

## 验证结果

- **`win-msvc-debug` (Windows, `-DLNV_WARNINGS_AS_ERRORS=ON`)**：
  - `lnv_ui_tests`：`169 tests, 0 failed`（exit 0）。
  - `lnv_app_tests`：`25 tests, 0 failed`（exit 0）。
  - `lnv_fuzz_dock_layout_replay tests/fuzz/corpus/dock_layout`：`replayed 13 inputs`（exit 0）。
  - `lnv_all_cpp_unity`：构建通过。
- **`win-clang-debug` (Windows, LLVM 21.1.0, `-DLNV_WARNINGS_AS_ERRORS=ON`)**：
  - `lnv_ui_tests`：`169 tests, 0 failed`（exit 0）。
  - `lnv_app_tests`：`25 tests, 0 failed`（exit 0）。
  - `lnv_fuzz_dock_layout_replay tests/fuzz/corpus/dock_layout`：`replayed 13 inputs`（exit 0）。
  - `lnv_all_cpp_unity`：构建通过。
- **`python tools/known_issues.py check`**：`Known issues check passed (225 entries).`。
- **`python tools/checks/check_repo.py`**：仅因本机未配置 `LNV_DXC` 而在 9 个着色器生成器检查处退出码 1，其余检查全部通过。

## 未改动与未测试项

- 未修改根目录 `KNOWN_ISSUES.md` 与 `HANDOFF.md`（按 `AGENTS.md` 留待汇总 PR 更新）。
- 未在 Linux（WSL 构建/ASan/TSan/libFuzzer 语料扩展运行）、macOS 或 Android 上测试。

## PR #336 审查修改（2026-12-21）

1. **KI-402（macOS 超时）**：`tests/conformance/platform/test_platform_sdl3.c` 的 `test_deep_parent_chain_detach_failure` 在 `__APPLE__` 上每条链改为 4 个窗口，其他平台保持 135 个；待 PR #336 macOS CI 跑完后补记新耗时至 `docs/known-issues/KI-402.md`。
2. **`lnv_node_detach` 文档**：`include/lunivect/ui.h` 的 `@return` 补上 `LNV_ERR_PRECONDITION (root of an active secondary viewport)`，并重新生成 `docs/api/reference/ui.md`。
3. **`lnv_node_focus` 重入关闭旧视口 IME**：清掉旧焦点登记后改为按旧视口 `!still_wanted && still_ime` 决定关闭，覆盖 `FOCUS_LOST` 回调将焦点移至第三视口非文本控件的情况，并新增自定义控件 `PrCStickyIme` 回归（保留 `34#4` 同视口文本框接手不误关）。
- 本机复验：`win-msvc-debug` 18/18 `ui.*` + `conformance.platform.deep_parent_chain_detach_failure` 通过；`win-clang-debug` 18/18 `ui.*` + `lnv_all_cpp_unity` 通过（0 警告）；`known_issues.py check` 通过（225 条）。

## KI-286 挑入（2026-12-21）

- 从 PR #338 的 `0b5b258d5` 挑入 KI-286 修复（按本分支结构适配，不含 macOS `word_mod` 测试改动）：`src/ui/widgets/widget_text_field.c`、`src/ui/widgets/widget_text_area.c`、`tests/fuzz/corpus/text_field/drag_stale_base_oob.bin`、`ui.pro.ki286_stale_drag_base_oob` 与 `docs/known-issues/KI-286.md`。
