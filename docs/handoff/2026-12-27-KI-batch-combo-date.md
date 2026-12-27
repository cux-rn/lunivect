# 交接：第 1 批旧问题修复（下拉框、数字框、日期时间框、字体选择器）

- **日期**：2026-12-27
- **分支**：`neon/KI-batch-combo-date`（基于 `main` 的 `ce5e82d8d`，已合入最新 `origin/main`）
- **状态**：implemented (untested on macOS、Android、iOS)，已按 Claude 审查意见完成 4 处修改并推送（未开 PR）
- **作者**：Neon

## 修复清单（含审查修订）

| 序号 | KI | 改动摘要 | 用例 | 改前失败 / 突变核验 |
|---|---|---|---|---|
| 1 | `KI-2114` | `SpinBox` 复用 `lnv_wsb_text_rect_` 与 `lnv_wsb_text_input_` 在获焦/点击文字区时请求 `LNV_TEXT_INPUT_DECIMAL`（`autocorrect = false`）；将 `FOCUS_LOST` 移到 `DISABLED` 判断前，保证失焦、禁用、销毁都关闭文字输入。 | `ui.pro.spin_box_text_input` | 改前 9 项失败；突变后 5 项失败。 |
| 2 | `KI-2125`（第 1、2 点；留第 3 点） | `SpinBox`、`ComboBox`、`PropertyGrid` 在失焦提交前检查 `LNV_UI_NODE_FLAG_TEARDOWN`；`Slider` 抽出 `lnv_wc_sl_release_`，第二根手指按下时先提交第一根手指的改动再接管，且不对仍在屏幕上的第一根手指调用 `lnv_ui_release_pointer` 以保住双指捏合（`ui.touch.controls_let_go`）。其余会“离开就确认”的控件已逐个排查：`TextField`、`TextArea`、`Calendar` 失焦不发提交事件，`ColorPicker` 文本框失焦已有 `TEARDOWN` 检查，`TableView` 无行内编辑。 | `ui.pro.destroy_while_typing_no_events`、`ui.widgets.controls.slider_second_finger_commits`、`ui.touch.controls_let_go` | 改前分别 18 / 5 项失败（`PropertyGrid` 改前 2 项目标文字被误改）；突变后分别 9 / 5 项失败。 |
| 3 | `KI-2122` | 新增内部标志 `LNV_UI_NODE_FLAG_NO_TAB`（`ui_internal.h` / `ui_events.c`：Tab 与方向焦点跳过，读屏仍可见，与 `LNV_UI_NODE_FLAG_FRAME` 区分），`ComboBox` 不再伪造自身 `tabIndex = -1`，删去 `forced_neg_tab_index`/`saved_tab_index` 及 `ui_props.c` 特例；`lnv_node_get` 读回应用原值并同步给内部 `TextField`；`FontPicker` 改写给 `st->combo`。`test_pro_combo_box_editable_oom` 同步改为核对 `cb` 保留原 `tabIndex`，`test_pro_combo_box_editable_while_typing` 的 `NOTHING` 分支提前写入 `EDITABLE = false` 以抵消去掉伪造 `TAB_INDEX` 后 `own_props` 省掉 1 槽导致的首次扩容。 | `ui.pro.combo_box_tab_index`、`ui.pro.combo_box_editable_oom`、`ui.widgets.font.tab_order` | 改前 10 项失败；突变后分别 7 / 2 项失败。 |
| 4 | `KI-2123` | `ComboBox` 抽出 `lnv_wcb_popup_width_` 并通过 `st->popup_width_late` 在 `lnv_wcb_arrange_`（`tf_node == 0` 提前返回前）跟踪控件宽度变化，使先开再布局与打开期间缩/扩宽都能同步弹出层宽度。 | `ui.pro.combo_box_popup_width_follows` | 改前 5 项失败；突变后 2 项失败。 |
| 5 | `KI-2001` | `ComboBox` 将单一布尔 `internal_prop_write` 改为 `own_write_prop` + `value_epoch`，属性回调进入即消费 `own_write_prop`，避免在 `selectedIndex` 回调或双向模型 `set` 中改 `editable`/`text` 被吞掉或覆盖。 | `ui.pro.combo_box_selected_index_cb_mutates` | 改前 10 项失败；突变后 10 项失败。 |
| 6 | `KI-2003`（剩第 1 处） | 按审查意见改为**后写者胜出**：去掉 `update_seq`、`readonly_text_update` 与 `ui_props.c` 特例（`ui_props.c` 相对 `main` 零改动），改为 `readonly_text_set`（只读时 `text` 变化置位、`selectedIndex` 变化或切回非编辑清零）并保留 `lnv_uibind_is_dirty_`。写相同值不算变化。 | `ui.pro.combo_box_readonly_to_editable_text`、`ui.text.combo_box_text_before_editable` | 改前 11 项失败；突变后 6 项失败。 |
| 7 | `KI-2117` | `DateTimePicker` 用 76 项有序 `uint32_t` 小表（304 字节，二分查找）覆盖 Unicode 17.0 全部非 ASCII `Nd` 十进制数字起点；AM/PM 首码点用 `lnv_utf8_decode` + `lnv_w_fold_cp_` 两侧大小写折叠匹配。 | `ui.widgets.date.picker_unicode_typing` | 改前 8 项失败；突变后 5 项失败。 |
| 8 | `KI-2119`（第 1 点 + 日历参考图；留第 2 点） | 新增内置文字 `LNV_UI_STR_TIME`（20u，`"Time"`），`DateTimePicker` 弹出层内时间框在 `semantics` 中读取它，重新生成 `schemas/api.schema.json` 与 `docs/api/reference/ui.md`。`ui_calendar_dark_150` 设为周日开头 + 显示周数，更新 D3D11/D3D12（WARP）、Vulkan（lavapipe）、GLES3（llvmpipe）四份参考图并目视确认。 | `ui.widgets.date.picker_popup_time_name`、`golden.{d3d11,d3d12,vulkan,gles3}.ui_calendar_dark` | 改前时间框 1 项失败、参考图 18186 像素差异；突变后时间框 4 项失败。 |
| 9 | `KI-2124`（第 1、3 点；留第 2 点） | 第 1 点：`FontPicker` 在 `LnvWfontRow_` 记录 `name_stale`，`lnv_wfont_row_bind_` / `lnv_wfont_late_` OOM 时重试，`lnv_wfont_read_list_` 仅在 `lnv_wfont_show_` 成功后更新 `st->lang_ref`；审查后为 `LnvUiLate_` 增加零分配的 `at_ns` / `lnv_ui_late_at_`，持久 OOM 退避 500 ms，使 `lnv_ui_needs_frame` 返回 `false` 并给出 deadline（空闲主循环可休眠）。第 3 点由 `88f2e0fac` 在根上解决，本次补回归用例。 | `ui.widgets.font.oom_retry`、`ui.widgets.color.register_before_basic` | `oom_retry` 改前 48 项失败（含 500 ms 退避断言改前 48 项失败），突变 `row_bind_` 失败 1 项；`register_before_basic` 改前即 0 失败，突变恢复错误日志失败 3 项。 |
| 10 | `KI-1200` | `DateTimePicker` 的 `FOCUS_LOST` 关掉文字输入并清状态后，若 `(n->flags & LNV_UI_NODE_FLAG_TEARDOWN) != 0u` 则不再调用 `lnv_wdtp_finish_`。 | `ui.widgets.date.picker_destroyed_while_typing` | 改前 14 项失败。 |
| 11 | `KI-1201` | `ColorPicker` 的 `lnv_wclr_end_drag_` / `lnv_wclr_release_` 增加 `release_capture` 参数，第二根手指接管时传 `false`（保留第一根手指的指针记录以支持双指捏合/旋转），抬起/取消/Escape/关闭弹出层时传 `true`。 | `ui.widgets.color.second_finger_pinch` | 改前 3 项失败。 |

## `hello-ui` Release 体积变化

在 Linux GCC 13.3 静态 Release（`linux-gcc-release`，`-DLNV_BUILD_SHARED=OFF -DLNV_BUILD_EXAMPLES=ON`）下对比 `origin/main` 与当前 `HEAD` 的 `examples/hello-ui`：

- 文件大小（未 strip）：`7,210,016` → `7,214,488`（**+4,472 字节**）
- 文件大小（strip 后）：`6,689,504` → `6,693,600`（**+4,096 字节**）
- 段大小（`size`）：`.text` `6,507,198` → `6,510,414`（**+3,216 字节**），`.data` `172,040` → `172,072`（**+32 字节**），`.bss` `22,968` → `22,968`（**0 字节**）
- `DateTimePicker`、`ColorPicker`、`FontPicker` 均未进入 `hello-ui` 链接产物。

## 审查后最终验证（全部 0 失败）

| 环境 / 检查项 | 范围与结果 |
|---|---|
| Windows Debug（MSVC，合入 `origin/main` 后） | `ui.widgets.` 166、`ui.pro.` 200、`ui.layout.` 38、`ui.semantics.` 19、`ui.events.` 23、`ui.a11y.` 18、`ui.text.` 36、`ui.touch.` 58、`ui.binding.` 10、`ui.core.` 33、`ui.custom.` 22（合计 623/623；注：无 `ui.focus` 前缀）；`lnv_layout_runtime_tests` 107/107；`lnv_layout_sema_tests` 26/26（初版跑过除 `ui.drag.` 外全部 31 组 1,235/1,235 + D3D11/D3D12 日历参考图 8/8） |
| Linux Clang ASan+UBSan+LSan（WSL，合入 `origin/main` 后） | 上述 11 个 UI 组 623/623 + `lnv_layout_runtime_tests` 107/107 + `lnv_layout_sema_tests` 26/26（0 失败、0 泄漏、0 ASan/UBSan 报错；初版跑过除 `ui.drag.` 外全部 31 组 1,235/1,235 + Vulkan/GLES3 日历参考图 8/8） |
| `gccsyn.sh` / `clangcl-tests.sh` | 相对 `origin/main` 改过的全部 16 个 `.c` 文件（15 个直接传参 + `golden_ui.c` 带 `LNV_GOLDEN_*` 宏）均为 `rc=0` / `all clean` |
| 仓库 / ABI / 登记 / KI 检查 | `check_repo.py` 通过、`check_abi.py --check` 通过（719 baseline functions, 1072 baseline constants, 438 experimental types）、`check_registered_tests.py` 通过、`known_issues.py check --no-table` 通过（594 entries） |

## 本次未做与未测项

- **按要求保留 open**：`KI-2125` 第 3 点、`KI-2119` 第 2 点、`KI-2124` 第 2 点。
- **Metal 参考图**：`tests/golden/ref/metal/ui_calendar_dark_150.png` 按审查安排由 Claude 在 macOS CI 补取。
- **未测项**：`ui.drag.` 组、macOS / Android / iOS、真实读屏软件 / 输入法 / 触摸屏。
