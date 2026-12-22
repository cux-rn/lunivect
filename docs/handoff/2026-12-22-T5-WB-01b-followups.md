# 2026-12-22 · T5-WB-01b-followups（PR #421 第三次复审遗留项 #1–#8 与补充测试）

- 分支：`neon/T5-WB-01b-followups`（基于 `neon/T5-WB-01-cmd-icons-keymap` `2ae0b885a`，仅推分支，不开 PR）
- 状态：`done (local Win Clang 21)`；未在 Linux/macOS/Android 或 WSL ASan/TSan 上测试

## 修改范围

逐条落实 PR `#421` 第三次复审中"放到下一个 PR"的第 1–8 项及 7 项建议补充测试（`N5`、`N7`、`N9`、`N14`、`N16`、`P9`、`P10`）：

1. **纯修饰键不清除重复键抑制**（`src/ui/ui_keymap.c`、`src/ui/ui_events.c`、`src/ui/ui_internal.h`）：
   - 导出 `lnv_ui_keymap_is_pure_modifier_`，补充 `CapsLock (57u)` / `ScrollLock (71u)` / `NumLock (83u)` 及 `LNV_KEY_SCANCODE_MASK` 解析。
   - `LNV_EVENT_KEY_DOWN` 在清除 `suppress_text_active` / `suppress_repeat_key_active` 前跳过纯修饰键。
2. **松开后重新按下解除抑制**（`tests/ui/test_workbench_p1.c`）：
   - 验证 `Ctrl+K, Backspace` 触发后松开并重新按住 `Backspace` 可正常连续删字（`"ABCD" -> "AB"`）。
3. **打开的弹出菜单同步刷新快捷键标签与宽度**（`src/ui/ui_keymap.c`、`TECH_DEBT.md`）：
   - 新增 `km_mark_all_menus_dirty_`，同时遍历 `ui->root` 和 `ui->popups`。
   - 更新 `TECH_DEBT.md` `TD-031` #4 备注为已在 `T5-WB-01b` 修复。
4. **位图图标上传失败时驱逐上一帧未绘制的旧位图并重试一次**（`src/ui/ui_icons.c`）：
   - 记录 `draw_frame` / `last_touched_frame`，`lnv_icon_upload_one_` 在 `lnv_render2d_image_create` 失败时调用 `lnv_icon_evict_stale_` 并重试一次。
   - 限制：图集满时，释放的是本次上传前还没画到的全部位图，仍在使用的会在绘制时重新上传，空白一帧（`TECH_DEBT.md` TD-031）。
5. **失败位图图标等待触发条件再重试，停止每帧错误日志刷屏**（`src/ui/ui_icons.c`）：
   - 增加 `upload_failed` / `upload_failed_gen`；在注册、替换、注销图标（`lnv_icon_reset_failures_`）或设备代际变化时重置。
6. **矢量换同名位图与内置箭头预标记**：
   - （a）`src/ui/ui_icons.c`：将活跃 `LNV_ICON_VECTOR` 替换为同名 `LNV_ICON_BITMAP` 时置 `ui->icons_need_rescan = true`。
   - （b）在以下 7 个控件的 `measure_` 中调用 `lnv_ui_icon_mark_needed_`：
     - `widget_combo_box.c`（`chevron-up`, `chevron-down`）
     - `widget_spin_box.c`（`chevron-up`, `chevron-down`）
     - `widget_table_view.c`（`chevron-up`, `chevron-down`）
     - `widget_tab_view.c`（`close`, `chevron-up`, `chevron-down`, `chevron-left`, `chevron-right`）
     - `widget_menu.c`（`check`, `chevron-left`, `chevron-right`）
     - `widget_tree_view.c`（`chevron-down`, `chevron-left`, `chevron-right`）
     - `widget_property_grid.c`（`chevron-down`, `chevron-left`, `chevron-right`）
7. **`CANCELLED` / `chord_pending` 回调移动焦点后重新取 `target`**（`src/ui/ui_events.c`）：
   - 在 `lnv_ui_keymap_cancel_pending_` 与 `lnv_ui_keymap_on_key_down_` 返回 `false` 后刷新 `target`。
   - 审查时改掉一处（Claude）：最初在 `lnv_node_focus` 里清除抑制标记，会让"两段快捷键跳到搜索框"的第二个字母打进搜索框，按住还会连续输入。标记只在松键、重新按下和窗口失焦时清除；`N14` 改为测试窗口失焦，并加了搜索框的测试。
8. **注释补充**（`include/lunivect/ui_workbench.h`）：
   - 为 `lnv_ui_keymap_set_user` 补充批量更新建议使用 `lnv_ui_keymap_load_json` 的注释。

## 修复前失败证据

在 `2ae0b885a` 上运行新增 `ui.workbench.r79_followups`（完整日志留存于本地构建日志目录 `wb01b_fail_before.txt`），关键失败输出（共 19 项失败，含 4 项初始测试构造参数待调整及真实复现）：

```text
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2216): strcmp(wb_get_text_(env.ui, tf1), "hello") == 0
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2234): strcmp(wb_get_text_(env.ui, tf1), "AB") == 0
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2261): strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+Shift+Alt+K, Ctrl+Shift+Alt+M") == 0
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2262): w_long > w_short + 20.0f
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2278): lnv_ui_keymap_set_chord_timeout_ms(env.ui, 50u) returned -1
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2287): cc.cancel_count == 1u (0 vs 1)
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2289): strcmp(wb_get_text_(env.ui, tf2), "X") == 0
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2341): strcmp(wb_get_text_(env.ui, tf2), "Q") == 0
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2454): out_px[0] > 200u && out_px[1] < 40u && out_px[2] < 40u
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2463): lnv_render2d_image_create(r2d, &ad, &app_img) returned -9
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2502): lctx.error_count == errs_after_first (15 vs 7)
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2505): out_px[1] > 180u && out_px[0] < 60u
  FAIL ui.workbench.r79_followups (.../test_workbench_p1.c:2537): out_px[0] > 200u && out_px[2] > 200u && out_px[1] < 40u
[FAIL] ui.workbench.r79_followups (19 checks)
```

注：修复前 `test_wb_r79_followups` 中的 `#1`（修饰键清除抑制）、`#3`（弹出菜单宽度 `w_long > w_short + 20.0f`）、`#4`（28 个 256×256 位图驱逐与 app 图像创建 `-9`）、`#5`（8 帧日志由 7 涨到 15）、`#6a`（矢量换同名位图首帧未切到品红）均为真实复现。

## 验证结果

- Windows Clang 21 Debug：
  - `lnv_ui_tests.exe ui.workbench. ui.widgets. ui.pro. ui.events.`：142 tests 中其余 141 项全过（首次运行 `r79_followups` 仅测试内 `LNV_ROUTING_DIRECT`/单调时间/`LNV_KEY_END` 夹具问题）；
  - 修正测试夹具（并补充 `lnv_node_focus` 清除文本抑制）后重跑 `lnv_ui_tests.exe ui.workbench.`：`15 tests, 0 failed`（含 `ui.workbench.r79_followups` 全项通过）。
- 未运行：Linux GCC / WSL ASan / TSan / macOS / Android。
