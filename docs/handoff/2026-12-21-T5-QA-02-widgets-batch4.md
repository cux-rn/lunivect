# Handoff — 2026-12-21 — T5-QA-02（43-widgets 第四批修复 Part 1）

## 摘要

本 PR 按第四批审查 `43-widgets` 分诊顺序，修复第一批高/中严重度与契约问题（11 项），每项均补回归测试与 `docs/known-issues/KI-1018.md`–`KI-1028.md`：

- `43#1`（高，`KI-1018`）：`src/ui/widgets/widget_text_field.c` — `undo_gen` 在 `lnv_wtf_undo_clear_` 递增，撤销/重做回调返回后复核节点、`undo_gen` 与 `undo_pos`，避免回调覆盖 `TEXT` 后 `undo_pos` 回绕到 `UINT32_MAX`。
- `43#2`（中，`KI-1019`）：`src/ui/widgets/widget_property_grid.c` — 修正把属性 ID 60 当作只读标志掩码的问题，反射属性 `e.read_only = false`。
- `43#4`（高，`KI-1020`）：`src/ui/widgets/widget_text_area.c` — `lnv_wta_move_visual_line_edge_`、`lnv_wta_sem_unit_range_`、`lnv_wta_sem_rects_` 经 `lnv_wta_raw_to_vis_line_off_` / `lnv_wta_vis_to_raw_line_off_` 转换预编辑偏移并钳位 `caret <= len`，防止换行+预编辑 `End`/`Shift+Home`/`Ctrl+C` 越界读。
- `43#5`（中，`KI-1021`）：`src/ui/widgets/widget_spin_box.c` — `lnv_wsb_sync_props_` 快照标量并在每次 `lnv_node_set_*` 后重新解析 `st`，防止双向绑定写回销毁节点导致释放后使用。
- `43#6`（中，`KI-1022`）：`src/ui/widgets/widget_property_grid.c` — `lnv_wpg_effective_ratio_` 与 `draw` 调用 `get_value` 前后升高 `callback_depth`、冲洗延迟销毁并复核 `lnv_wpg_resolve_` 与 `reload_gen`（`draw` 提前退出时成对 `lnv_canvas_pop`）。
- `43#9`（中，`KI-1023`）：`src/ui/widgets/widget_text_area.c` — `lnv_wta_sem_rects_` 在 `lnv_wta_acquire_layout_` 之前用 `lnv_wta_line_y_` 跳过视口外行并在底边外 `break`。
- `43#10`（中，`KI-1024`）：`src/ui/widgets/widget_toast.c` — 截止时间与剩余时间统一使用 `ui->frame.time_ns` 虚拟时钟。
- `43#13`（中，`KI-1025`）：`src/ui/widgets/widget_combo_box.c` — 在 `lnv_wcb_revert_escape_`、`set_items` 与 `on_model_changed` 中按当前项数钳位 `pre_open_index`/`pre_edit_index`。
- `43#16`（低-中，`KI-1026`）：`src/ui/widgets/widget_text_field.c` — 撤销条目记录 `old_cap`/`new_cap`，通过 `lnv_wtf_replace_range_ex_` 返回实际插入字节数，修复 `maxLength` 截断后撤销/重做多删文本与分配器尺寸不匹配。
- `43#18`（中，第一批，`KI-1027`）：`widget_text_field.c` 补齐 `unit_range`/`rects`/`hit_test` 语义回调（遵守 `LNV_PROP_PASSWORD` 遮罩）；`widget_text_area.c` 补齐 `semantic_info` 选区字段；`widget_rich_text.c` 在 `sub_id == 0` 时填充选区字段。（`TableView` 与可编辑 `ComboBox` 高亮项留待 Part 2。）
- `43#19`（中，`KI-1028`）：`src/ui/widgets/widget_spin_box.c` — `prop_changed_` 处理 `MIN`/`MAX`/`STEP`/`DECIMALS`（按 `lnv_uiprop_eval_` 返回值区分来源）；`POINTER_WHEEL` 忽略 `!isfinite(wy) || wy == 0.0f`。

## 回归测试（`tests/ui/widgets/test_widgets_pro.c`）

- `ui.pro.b4_w1_text_field_undo_reentry_and_maxlen`
- `ui.pro.b4_w2_property_grid_reflection_and_get_value_refresh`
- `ui.pro.b4_w4_text_area_preedit_home_end_and_sem`
- `ui.pro.b4_w5_spin_box_binding_destroy_and_props_wheel`
- `ui.pro.b4_w10_toast_virtual_clock_timeout`
- `ui.pro.b4_w13_combo_box_escape_clamps_pre_open`

验证时顺带修正测试代码两处问题：`b4pg_get_` 移除去 `const` 强转（改为 `bool *refreshed_ptr`）；`test_b4_w4_text_area_preedit_home_end_and_sem` 补齐 `memset(&si, 0, sizeof(si)); si.size = (uint32_t)sizeof(si);`（此前仅因 MSVC Debug `/RTC1` 填充字节而通过，WSL `linux-gcc-release` 检出）。

## 验证结果

- `win-msvc-debug`：`lnv_ui_tests ui.pro.` — `70 tests, 0 failed`。
- `win-clang-debug`（Clang 21.1.0，`-DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_ui_tests ui.pro.` — `70 tests, 0 failed`；`lnv_all_cpp_unity` 编译链接通过。
- WSL `linux-gcc-release`（GCC 13.3.0，`-DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_ui_tests ui.pro.` — `70 tests, 0 failed`。
- WSL `linux-clang-asan`（Clang 18.1.3，ASan+LSan+UBSan，`-DLNV_WARNINGS_AS_ERRORS=ON`）：`ui.pro.b4_` `6/6` 通过，无 ASan/UBSan 错误、无 Lunivect 内存泄漏（进程退出时报告的 112 字节 `2×56 B` `<unknown module>` 间接泄漏来自 Mesa llvmpipe 驱动线程初始化）。
- `python tools/known_issues.py check`：`Known issues check passed (259 entries).`
- 未在 macOS / Android 真机上测试（CI 覆盖 macOS 与 Android 构建）。

## 后续（Part 2）

- `43#3, #8, #11, #12, #14, #15, #17, #20–#24` 与 `43#18` 剩余部分（`TableView` 语义、可编辑 `ComboBox` 高亮项报告）。
