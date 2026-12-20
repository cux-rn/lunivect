# 2026-12-20 T5-QA-02 PR E：UI 内存安全与无障碍隐私修复

分支：`neon/T5-QA-02-ui-mem-safety-privacy`（基于 `cab10c458`）
状态：implemented (untested on macOS and Android)

## 变更范围与修复摘要

- **§0 / `KI-200` (`src/ui/widgets/widget_text_area.c:620`)**：`lnv_wta_apply_splice_` 先比较 `ins_lines > LNV_TEXT_AREA_MAX_LINES` 再做减法比较，修复 `1,000,001` 个换行时的 `uint32_t` 下溢回绕；回归测试 `ui.pro.prE_text_area_max_lines_and_wrap_select_all` 并在 `tests/fuzz/fuzz_text_area.c` 新增 `NL01` 语料触发（`tests/fuzz/corpus/text_area/seed_max_lines.bin`）。
- **`33#1` / `KI-201` (`src/ui/widgets/widget_text_area.c:912`)**：`lnv_wta_draw_` 在 `lnv_text_layout_selection_rects` 返回超过 4 个矩形时经 `lnv_mul_overflow_size` 溢出检查后临时堆分配重查并绘制完整选区；分配失败回退栈数组并夹紧至 `4u`。
- **`33#7` / `39#1` / `KI-202` (`src/ui/widgets/widget_toast.c`)**：抽取溢出检查的 `lnv_wto_ensure_cap_`；所有 `lnv_wto_remove_at_` 调用（`TIMER` 循环、`POINTER_DOWN` 关闭、`lnv_toast_host_push` 驱逐循环、`lnv_toast_host_dismiss`）后均重新 `lnv_wto_resolve_` 并夹紧索引；`push` 驱逐循环增加迭代上限保护，驱逐后再次确保容量并延迟分配 `next_id`；标脏统一改用 `lnv_ui_mark_node_dirty_handle_`。
- **`33#9` / `KI-203` (`src/ui/widgets/widget_property_grid.c`)**：`lnv_wpg_reload_source_` 改为接收句柄 `LnvNode`，在 `count`/`describe` 期间持有 `callback_depth` 并在返回后 flush + 重新解析，新增 `reload_gen` 防重入覆盖，构建全部成功后才替换旧数据；`lnv_property_grid_set_value` 在 `set_value` 期间持有 `callback_depth` 并在派发 `PROPERTY_CHANGE` 前重新解析；`POINTER_DOWN`/`POINTER_UP` 在 `lnv_node_focus` 后重新解析并校验 `(uint32_t)row < st->row_count`；`lnv_wpg_activate_row_` 在 `get_value` 前拷贝标量字段。
- **`33#8` / `39#2` / `KI-204` (`src/ui/widgets/widget_property_grid.c`)**：`LnvUiPropertyGridState_` 新增 `group_cap`，缩容成功置 `next_gcount`、失败保留 `count`，所有释放路径按 `group_cap` 释放；新增关闭 `LNV_CONTEXT_TRACK_ALLOCATIONS` 并包裹 no-shrink `realloc` 的 `LnvTrackingAllocator` 回归测试。
- **`36#1` / `KI-205` (`src/ui/ui_semantics.c`)**：`lnv_ui_semantic_action_ex(LNV_SEM_ACTION_SET_VALUE)` 在 `lnv_node_set` 前复制旧字符串（256 字节栈缓冲或经 `ui->alloc` 溢出检查堆分配），并在错误返回和 `lnv_uiev_dispatch_ext_` 返回后释放堆副本；新增短/长字符串双路径回归测试。
- **`36#3` / `KI-206` (`src/ui/ui_semantics.c`、`src/app/a11y_win32.cpp`、`src/app/a11y_win32_internal.h`)**：双层拦截密码字段的实时区域明文播报：`ui_semantics.c` 在 `lnv_uisem_on_prop_changed_` 检查 `LNV_PROP_PASSWORD` 与 `LNV_SEM_FLAG_IS_PASSWORD`；`a11y_win32.cpp` 在处理 `LNV_SEM_EVENT_LIVE_REGION` 前再次检查 `LNV_SEM_FLAG_IS_PASSWORD` 做纵深防御。新增内部测试钩子 `lnv_a11y_win32_set_notification_hook_for_test_` 与测试 `a11y.win32.password_live_region_suppressed`。
- **`36#2` / `KI-207` (`src/ui/ui_popup.c:264`)**：调用 `lnv_uisem_notify_node_destroyed_` 期间持有 `ui->callback_depth++` / `--`，返回后 flush 并重新解析 `cn`。
- **统一按句柄标脏 / `KI-207`**：在 `src/ui/ui_internal.h` / `src/ui/ui_tree.c` 新增 `lnv_ui_mark_node_dirty_handle_(LnvUi *ui, LnvNode handle, uint32_t dirty_bits)`，并将 `src/ui/` 中跨回调/派发/焦点切换/属性写入后的 `lnv_ui_mark_node_dirty_` 替换为按句柄标脏（涵盖 `ui_tree.c`、`widget_text_area.c`、`widget_toast.c`、`widget_property_grid.c`、`widget_combo_box.c`、`widget_rich_text.c`、`widget_spin_box.c`、`widget_tree_view.c`、`widget_table_view.c`、`widget_list_view.c`、`widget_tab_view.c`、`widget_menu.c`、`widget_controls.c`、`widget_dock_space.c`）。同时在 `widget_combo_box.c` / `widget_spin_box.c` / `widget_text_area.c` 派发间补充重新解析。
- **全内置控件自毁重入矩阵测试 (`tests/ui/test_ui_reentrancy_matrix.c`)**：自动枚举 `ui->classes` 全部具体内置控件与 `ui->events` 全部已注册事件，在回调与外部模型/属性源回调内销毁控件并核验 `LnvTrackingAllocator` 零泄漏。矩阵测试首次运行时捕获 `ListView` 在 `lnv_list_view_set_model` 的 `subscribe` 回调自毁控件时 `0xC0000005` 崩溃，已同步修复 `widget_list_view.c`、`widget_tree_view.c`、`widget_table_view.c`、`widget_combo_box.c` 的 `set_model`（`unsubscribe`/`subscribe` 期间持有 `callback_depth`、返回后重新解析、若已销毁则退订新模型并返回 `LNV_ERR_STALE_HANDLE`）。

## 未改动 / 按核实跳过项

- `33#5` 以及 `33#2` / `33#6` 中“写属性后 `st` 失效”的部分：核实结论为不复现（`PROPERTY_CHANGED` 在帧末统一派发，`lnv_node_set_*` 不会立刻执行用户回调），本 PR 未作无效改动。
- `36#2` 中 `ui_tree.c` 的三处调用：已持有 `callback_depth`，仅修补了 `ui_popup.c:264`。
- `39#3` 及 `src/ext/model_import/`、`src/gpu/`、`src/scene3d/`、`src/render3d/`：按批次边界本 PR 未触碰。
- `KNOWN_ISSUES.md` 与 `HANDOFF.md`：按 `AGENTS.md` 规范未修改快照文件，已登记 `docs/known-issues/KI-200.md` 至 `KI-207.md`。

## 已验证结果（Windows 本机）

- **修复前复现 (`win-clang-debug`)**：
  - `ui.semantics.ex.prE_set_value_old_string_password_live_and_popup` 5 项失败（短/长 `old_value` UAF、`TextField` 与自定义密码控件均产生 `live_cnt == 1`）。
  - `ui.pro.prE_text_area_max_lines_and_wrap_select_all` 6 项失败（`1,000,001` 换行返回 `0` 且 `verify_for_test_` 返回 `-18`；超 4 折行选区绘制报 `lnv_canvas_fill_rounded_rect: non-finite rect or radii`）。
  - `ui.matrix.all_builtin_widgets_self_destroy` 在 `ListView` 崩溃（退出码 `-1073741819` / `0xC0000005`）。
- **修复后 (`win-clang-debug`)**：
  - `lnv_ui_tests`、`lnv_a11y_win32_tests`、`lnv_all_cpp_unity` 构建零错误零警告。
  - `lnv_ui_tests.exe`：`162 tests, 0 failed`（含 `ui.matrix.all_builtin_widgets_self_destroy`）。
  - `lnv_a11y_win32_tests.exe a11y.win32.`：`11 tests, 0 failed`。
  - `lnv_fuzz_text_area_replay.exe`：`replayed 3 inputs`（退出码 `0`）。
- **修复后 (`win-msvc-debug`)**：
  - `lnv_ui_tests`、`lnv_a11y_win32_tests`、`lnv_all_cpp_unity` 构建零错误零警告。
  - `lnv_ui_tests.exe`：`162 tests, 0 failed`。
  - `lnv_a11y_win32_tests.exe a11y.win32.`：`11 tests, 0 failed`。

- **修复后 (`linux-gcc-release`, WSL `Lunivect-CI`, `-DLNV_WARNINGS_AS_ERRORS=ON`)**：
  - `python3 tools/checks/check_repo.py`：通过。
  - `lnv_ui_tests`：`162 tests, 0 failed`（含 `ui.matrix.all_builtin_widgets_self_destroy`）。
  - `lnv_all_cpp_unity`：构建零错误零警告。
- **修复后 (`linux-clang-asan`, WSL `Lunivect-CI`, `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libvulkan_lvp.so`, `lsan.supp`)**：
  - `lnv_ui_tests`：`162 tests, 0 failed`，零 ASan/LSan/UBSan 报错。
  - `lnv_fuzz_text_area_replay tests/fuzz/corpus/text_area`：`replayed 3 inputs`，退出码 `0`。

## 未测试项

- 未在 Linux TSan、libFuzzer 持续运行、macOS 或 Android 上测试（交由 CI）。
