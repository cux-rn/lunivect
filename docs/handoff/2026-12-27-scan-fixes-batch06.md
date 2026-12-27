# Handoff: 2026-12-27 Batch 6 (Custom Widgets & ScrollArea Scan Fixes)

- 分支：`neon/scan-fixes-3`（基于 `origin/main` `c6e5b591a`）
- 范围：自定义控件、`ScrollArea`、`LnvGlyphGrid`、触摸手势、滚动条动画、`examples/custom-widget` 与指南（`KI-1268`–`KI-1279`；原审查第 6 项计时器回调已于第 10 批 `KI-1264` 修复并跳过）。

## 已完成改动（一处一提交，先写失败用例验证改前失败）

- `3328fce2f`：登记 `docs/known-issues/KI-1268.md`–`KI-1279.md`。
- `2fe3ce421`（**KI-1268**）：`src/ui/ui_glyph_grid.c` 改为使用 `g->fonts` 排版，不再读取可能已替换释放的 `lnv_ui_fonts(g->ui)`；复查 `src/` 其余 `LnvFontFace` 引用未见同类问题。用例：`ui.grid.font_swap_keeps_own_fonts`。
- `7a8be7456`（**KI-1269**）：`src/ui/ui_touch.c` 对 `touch_drag` 回调包上 `lnv_ui_begin_read_only_` / `lnv_ui_end_read_only_`，在 `lnv_uitouch_part_` / `lnv_uitouch_owner_` 之后重查节点并刷新延迟销毁。用例：`ui.touch.touch_drag_read_only`。
- `fdc07f107`（**KI-1271**）：`src/ui/ui_internal.h`、`src/ui/ui_touch.c` 为 `LnvUiPinch_` 增加 `bool refused[2]`，分别追踪 pinch 与 rotate 的拒绝状态，拒一保留另一。用例：`ui.touch.pinch_rotate_refuse_one_keeps_other`。
- `fc9170dfc`（**KI-1275**）：`src/ui/ui_touch.c` `lnv_uitouch_node_left_` 不再受 `tr->touch.mode` 限制，任何模式下子树被摘除/销毁都将 `tr->touch.hit` 移到 `old_parent`。用例：`ui.touch.child_removed_moves_touch_hit_to_parent`。
- `efa2bc379`（**KI-1272**）：`src/ui/ui_scrollbar.c` 倒退时钟 `dt` 钳位为 0，全部 4 处截止时间加法统一走饱和辅助 `lnv_ui_deadline_add_`；复查 `src/ui/` 其余时间戳加法均已走饱和路径。用例：`ui.scroll.bar_clock_jump_and_max_time`。
- `da0c6845b`（**KI-1270**）：`src/ui/widgets/widget_scroll_area.h`、`src/ui/widgets/widget_scroll_area.c`、`include/lunivect/ui_custom.h`、`docs/api/reference/ui.md` 限制 `row_height <= 1e6` DIP 并在 `first_row_y` 单次浮点舍入。用例：`ui.rows.row_height_limit`。
- `77d47d2b5`（**KI-1273**）：`src/ui/widgets/widget_scroll_area.c` `lnv_uiarea_area_ok_` 对 `area` 改用 `lnv_uiarea_extent_ok_` 检查 `1e30` 上限（同时覆盖 `ScrollArea` 与 `ZoomArea`）。用例：`ui.area.area_and_empty_row_limits`。
- `911d16867`（**KI-1274**）：`src/ui/widgets/widget_scroll_area.c` 当 `pos + move == pos` 时跳过该轴并清零 `st->following`，避免大坐标下无限请求帧。用例：`ui.area.follow_stops_when_pos_stalls`。
- `61214dda5`（**KI-1279**）：`src/ui/widgets/widget_scroll_area.c`、`widget_color_picker.c`、`widget_color_well.c`、`widget_date_time_picker.c`、`widget_font_picker.c` 在分配主题或注册依赖前先检查线程与类是否已注册。用例：`ui.area.register_already_exists_under_oom`。
- `18b20577a`（**KI-1277**）：`src/ui/ui_custom.c` `lnv_node_text_style` 先清零 `*out_style` 再校验 `ui != NULL`；核查 `ui_custom.h` 其余有清零承诺的 API 均已先清零。用例：`ui.kit.nothing_there`。
- `d14e00a7f`（**KI-1278**）：`src/ui/ui_text_ext.c` `lnv_uitext_ext_view_` 在 `LOST` 退化路径仅当 `out->feature_count > 0u` 时才置 `out->features = out->own`。用例：`ui.kit.text_style_out_of_memory`。
- `bfacb3ca7`（**KI-1276**）：`examples/custom-widget/log_view.c`、`examples/custom-widget/log_view_test.c`、`docs/guides/07-custom-widgets.md` 为 `on_row`/`on_row_action`/`on_focused_row`/`read_line` 补行号越界保护，并在 `log_view_set_source`/`log_view_set_count` 立即同步 `ScrollArea` 行数。用例：`example.custom_widget`。

## 验证状态

- `done (CI-equivalent local Windows Debug + WSL Clang ASan+UBSan+LSan + WSL GCC Release)`；macOS / Android / iOS 未测。
- 全部 33 个非 `ui.drag.` 的 `ui.*` 分组在 Windows Debug（430 + 204 + 817，及 `LNV_TEST_DERIVED=1` 287）与 WSL Clang ASan+UBSan+LSan（430 + 204 + 817，及 `LNV_TEST_DERIVED=1` 287）全部 0 失败；WSL GCC Release 430 + 287（`LNV_TEST_DERIVED=1`）+ `custom-widget` 全部 0 失败；`gccsyn.sh`、`clangcl-tests.sh`、`gccamal.sh`、`clangamal.sh`、`check_registered_tests.py`、`check_abi.py --check`、`known_issues.py check --no-table`、`check_repo.py` 全部通过。
