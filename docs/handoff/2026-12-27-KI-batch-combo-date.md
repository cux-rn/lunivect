# 交接：第 1 批旧问题修复（下拉框、数字框、日期时间框、字体选择器）

- **日期**：2026-12-27
- **分支**：`neon/KI-batch-combo-date`（基于 `main` 的 `ce5e82d8d`）
- **状态**：implemented (untested on macOS、Android、iOS)，等 Claude 审查（未开 PR）
- **作者**：Neon

## 修复清单（按次序）

| 序号 | KI | 改动摘要 | 用例 | 改前失败 / 突变核验 | 提交 |
|---|---|---|---|---|---|
| 1 | `KI-2114` | `SpinBox` 复用 `lnv_wsb_text_rect_` 与 `lnv_wsb_text_input_` 在获焦/点击文字区时请求 `LNV_TEXT_INPUT_DECIMAL`（`autocorrect = false`）；将 `FOCUS_LOST` 移到 `DISABLED` 判断前，保证失焦、禁用、销毁都关闭文字输入。 | `ui.pro.spin_box_text_input` | 改前 9 项失败；突变后 5 项失败。 | `1d752dae8` |
| 2 | `KI-2125`（第 1、2 点；留第 3 点） | `SpinBox` 与 `ComboBox` 在 `FOCUS_LOST` 提交前检查 `LNV_UI_NODE_FLAG_TEARDOWN`；`Slider` 抽出 `lnv_wc_sl_release_`，第二根手指按下时先提交第一根手指的改动再接管，且不对仍在屏幕上的第一根手指调用 `lnv_ui_release_pointer` 以免破坏双指捏合（后于 `55418dfab` 补修 `ui.touch.controls_let_go`）。 | `ui.pro.destroy_while_typing_no_events`、`ui.widgets.controls.slider_second_finger_commits` | 改前分别 18 / 5 项失败；突变后分别 9 / 5 项失败。 | `0faad40eb`、`55418dfab` |
| 3 | `KI-2122` | `ComboBox` 新增 `lnv_wcb_sync_tf_tab_index_` 在创建内部文本框与 `LNV_PROP_TAB_INDEX` 变更时同步 `tabIndex`（含 OOM 回滚）；`ui_props.c` 对 `ComboBox` 写入 `tabIndex = -1` 绕过相等短路，使其能覆盖内部 `-1`；`FontPicker` 改为把 `tabIndex` 写给 `st->combo`。 | `ui.pro.combo_box_tab_index`、`ui.widgets.font.tab_order` | 改前 10 项失败；突变后分别 7 / 2 项失败。 | `99a3b15d4` |
| 4 | `KI-2123` | `ComboBox` 抽出 `lnv_wcb_popup_width_` 并通过 `st->popup_width_late` 在 `lnv_wcb_arrange_`（`tf_node == 0` 提前返回前）跟踪控件宽度变化，使先开再布局与打开期间缩/扩宽都能同步弹出层宽度。 | `ui.pro.combo_box_popup_width_follows` | 改前 5 项失败；突变后 2 项失败。 | `4d6a4c6f5` |
| 5 | `KI-2001` | `ComboBox` 将单一布尔 `internal_prop_write` 改为 `own_write_prop` + `value_epoch`，属性变更进入即消费 `own_write_prop`，并在外部改动 `editable`/`text`/`selectedIndex` 时递增 `value_epoch`，避免在 `selectedIndex` 回调或双向模型 `set` 中改 `editable`/`text` 被吞掉或覆盖。 | `ui.pro.combo_box_selected_index_cb_mutates` | 改前 10 项失败；突变后 10 项失败。 | `199b9ada6` |
| 6 | `KI-2003`（剩第 1 处） | `LnvUi` 增加 `update_seq` 与 `lnv_uibind_is_dirty_`，`ui_props.c` 对只读 `ComboBox` 写入相同 `text` 也做无分配通知。只读选中后切 `editable = true` 时将选中项文字写回 `LNV_PROP_TEXT` 及绑定模型；同一次更新里若应用在选中之后自己写了 `text`（或 `text` 绑定待刷），则以应用文字为准，不匹配时 `selectedIndex = -1`；若随后又设 `selectedIndex` 则清 `readonly_text_update` 让后写者胜出（`55418dfab` 修 `ui.text.combo_box_text_before_editable`）。 | `ui.pro.combo_box_readonly_to_editable_text`、`ui.text.combo_box_text_before_editable` | 改前 11 项失败；突变后 6 项失败。 | `88bdb230e`、`55418dfab` |
| 7 | `KI-2117` | `DateTimePicker` 用 76 项有序 `uint32_t` 小表（304 字节，二分查找）覆盖 Unicode 17.0 全部非 ASCII `Nd` 十进制数字起点；AM/PM 首码点用 `lnv_utf8_decode` + `lnv_w_fold_cp_` 两侧大小写折叠匹配。 | `ui.widgets.date.picker_unicode_typing` | 改前 8 项失败；突变后 5 项失败。 | `9883d95f6` |
| 8 | `KI-2119`（第 1 点 + 日历参考图；留第 2 点） | 新增内置文字 `LNV_UI_STR_TIME`（20u，`"Time"`），`DateTimePicker` 弹出层内时间框在 `semantics` 中读取它（支持 `lnv_ui_set_string_overrides`），并重新生成 `schemas/api.schema.json` 与 `docs/api/reference/ui.md`。将 `ui_calendar_dark_150` 设为周日开头 + 显示周数，更新 D3D11/D3D12（WARP）、Vulkan（lavapipe）、GLES3（llvmpipe）四份参考图并目视确认。 | `ui.widgets.date.picker_popup_time_name`、`golden.{d3d11,d3d12,vulkan,gles3}.ui_calendar_dark` | 改前时间框 1 项失败、日历参考图 18186 像素差异；突变后时间框 4 项失败。 | `e09040804`、本提交 |
| 9 | `KI-2124`（第 1、3 点；留第 2 点） | 第 1 点：`FontPicker` 在 `LnvWfontRow_` 记录 `name_stale`，`lnv_wfont_row_bind_` 写 `accessibleName` OOM 或 `lnv_wfont_late_` 重列字体 OOM 时登记 `lnv_ui_late_` 到下一帧重试，且 `lnv_wfont_read_list_` 仅在 `lnv_wfont_show_` 成功后更新 `st->lang_ref`。第 3 点：实测 `88f2e0fac` 已在 `lnv_uireg_register_builtin_class_` 去掉重复注册错误日志，本次补充回归用例（突变恢复错误日志可触发 3 项失败，含预期 2 条 `ALREADY_EXISTS` 错误）。 | `ui.widgets.font.oom_retry`、`ui.widgets.color.register_before_basic` | `oom_retry` 改前 48 项失败，突变 `row_bind_` 失败 1 项；`register_before_basic` 改前已 0 失败（已由 `88f2e0fac` 修复），突变后 3 项失败。 | `636391922` |

## 新登记的问题

- **`KI-1200`**（`docs/known-issues/KI-1200.md`）：`DateTimePicker` 在输入或未提交状态下被 `lnv_node_destroy` 销毁时，`lnv_wdtp_event_` 的 `FOCUS_LOST` 未检查 `LNV_UI_NODE_FLAG_TEARDOWN`，会调用 `lnv_wdtp_finish_` 写回属性/模型并派发 `onChange`/`onValueCommitted`。未在本批改动，留待后续处理。
- **`KI-1201`**（`docs/known-issues/KI-1201.md`）：`ColorPicker` 的 `lnv_wclr_pointer_down_` 在第二根手指接管时经 `lnv_wclr_release_` → `lnv_wclr_end_drag_` 调用 `lnv_ui_release_pointer`，会清掉仍在屏幕上的第一根手指的指针记录，导致外层双指捏合/旋转无法触发。未在本批改动，留待后续处理。

## 本次未做与未测项

- **有意留待后续（按要求保留在对应 KI 中）**：`KI-2125` 第 3 点（弹出层内容销毁）、`KI-2119` 第 2 点（`DateTimePicker` 粘贴）、`KI-2124` 第 2 点（字体语言子标签区分）。
- **Metal 参考图未更新**：`tests/golden/ref/metal/ui_calendar_dark_150.png` 需在 macOS CI 上更新；更新前 macOS 上 `golden.metal.ui_calendar_dark` 会失败。
- **未测项**：`ui.drag.` 组（按本机规则跳过）、macOS / Android / iOS、真实读屏软件 / 输入法 / 触摸屏。

## 验证结果（全部 0 失败）

| 环境 / 检查项 | 范围与结果 |
|---|---|
| Windows Debug（MSVC） | `lnv_ui_tests` 除 `ui.drag.` 外全部 31 组 1,235 条（0 失败；含 `55418dfab` 后复测 `ui.text.` 36、`ui.touch.` 58、`ui.pro.combo_box_` 28、`ui.widgets.controls.` 7）；`lnv_layout_runtime_tests` 107/107；`lnv_layout_sema_tests` 26/26；`golden.{d3d11,d3d12}.ui_calendar_` 8/8（WARP） |
| Linux Clang ASan+UBSan+LSan（WSL） | `lnv_layout_runtime_tests` 107/107；`lnv_layout_sema_tests` 26/26；`lnv_ui_tests` 除 `ui.drag.` 外全部 31 组 1,235/1,235（0 泄漏、0 ASan/UBSan 报错）；`golden.{vulkan,gles3}.ui_calendar_` 8/8（lavapipe / llvmpipe） |
| Linux GCC Release（WSL） | `lnv_layout_runtime_tests` 107/107；`lnv_layout_sema_tests` 26/26；`lnv_ui_tests` 除 `ui.drag.` 外全部 31 组 1,235/1,235；`golden.{vulkan,gles3}.ui_calendar_` 8/8 |
| 改过的全部 14 个 `.c` 文件检查 | `clangcl-tests.sh`（13 个文件 `all clean` + `golden_ui.c` 带 `LNV_GOLDEN_*` 宏 `rc=0`）；`gccsyn.sh`（13 个文件 `rc=0` + `golden_ui.c` 带 `LNV_GOLDEN_FONT_PATH` `rc=0`） |
| 单文件合并版检查 | `gccamal.sh`（GCC `-O3` full）：`gcc rc=0`；`clangamal.sh`：`clang render2d rc=0`、`clang++ render2d rc=0`、`clang full rc=0`、`clang++ full rc=0` |
| 仓库 / ABI / 登记 / KI 检查 | `check_repo.py` 通过；`check_abi.py --check` 通过（719 baseline functions, 1072 baseline constants, 438 experimental types）；`check_registered_tests.py` 通过；`known_issues.py check --no-table` 通过（594 entries） |
