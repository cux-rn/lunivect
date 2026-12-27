# 交接：第 7 批（选择器、日期、语言与排序缺陷修复）

- 日期：2026-12-27
- 作者：Neon
- 分支：`neon/scan-fixes-4`（基线 `origin/main` `a74299161`）
- 状态：implemented (untested on macOS for Apple `lnv_date_cf_has_`; `KI-1298` 12 小时制 `0:` 项待确认)

## 修复汇总

- **KI-1295**（`8b9d0d0e2`）：`DateTimePicker` 关闭弹出层写入 `open = false` 时若双向绑定模型同步写回 `open = true`，通过 `closing_open` 守卫跳过重入 `lnv_wdtp_open_` 中的 `lnv_wdtp_finish_`，并在写回返回后保留原 `base_has`/`base`/`user_changed`/`replaced` 基线而不提前派发 `onValueCommitted`。用例：`ui.widgets.date.picker_open_kept_by_model`。
- **KI-1296**（`1b3426e43`）：在 `ui_popup.c` 集中新增 `lnv_uipop_close_disabled_anchors_`（从 `ui_props.c` 的 `LNV_PROP_ENABLED` 修改/清除与 `lnv_uipop_close_hidden_anchors_` 调用），锚点自身或祖先被禁用时立即以 `LNV_POPUP_CLOSE_PROGRAM` 关闭轻退弹出层；关闭时不把焦点恢复到不可交互节点；`ComboBox` 在 `LNV_STATE_DISABLED` 拦截前处理 `FOCUS_LOST`。用例：`ui.popup.disable_closes_open_popups`（覆盖 `DateTimePicker`、`ColorWell`、只读 `ComboBox`、`FontPicker`、`Menu` 按钮的自禁用与祖先禁用）。
- **KI-1297**（`d7ee36c28`）：`ComboBox` 新增 `source_epoch` 跨 `subscribe`/`unsubscribe` 检测数据源重入切换，`set_items` 退订旧模型外包 `callback_depth` 与延迟销毁冲洗，重入后外层释放临时缓冲或退订新模型并直接返回。用例：`ui.pro.combo_box_unsubscribe_reentry_source_swap`。
- **KI-1298**（`be57c5711`，部分修复）：`DateTimePicker` 两位年份展开改为不超过今年往后 20 年且不超 `[LNV_DATE_MIN_YEAR, LNV_DATE_MAX_YEAR]` 的最近年份，允许两位 `"00"`，继续拒绝 `"0000"` 与越界年份。用例：`ui.widgets.date.picker_two_digit_year`。**未改部分**：12 小时制 `"0"`/`"00"` 与既有测试 `tests/ui/widgets/test_widgets_date.c:1506`（`{&dw_english, DW_T, "14:30", "0:", "12:[30] PM", "12:30", 1u, 0u}`）直接冲突，保持未动并在交接/报告中待架构确认。
- **KI-1299**（`83d0fac6e`）：`DateTimePicker`、`ColorWell`、`ComboBox`（含 `FontPicker`）在写完 `LNV_PROP_OPEN` / `open_changed` 后复核 `st->is_open`，若已被模型同步关闭则直接返回，不再发送多余的 `LNV_SEM_STATE_EXPANDED` 或聚焦已脱离弹出层子控件。用例：`ui.widgets.date.picker_open_denied_by_model`、`ui.widgets.color.well_open_denied_by_model`、`ui.widgets.font.open_denied_by_model`、`ui.pro.combo_box_open_denied_by_model`。
- **KI-1300**（`57c949f26`）：`lnv_platform_date_style` 改用共享 `lnv_locale_tag_ok_` 校验语言标签，非法标签直接返回 `LNV_ERR_INVALID_ARGUMENT` 且不改动输出；Apple `lnv_date_cf_has_` 对 `NULL`/空语言码返回 `false`（未在 macOS 上测试）。用例：`platform.date_style.errors`、`platform.date_style.system`（含 `#if defined(LNV_PLATFORM_APPLE)` 的 `"und"` 检查）。注：`lnv_locale_tag_ok_` 要求首段为 2–8 个字母，故 `"x-private"` 在各平台均直接返回 `LNV_ERR_INVALID_ARGUMENT`。
- **KI-1301**（`bf1afba21`）：`ComboBox` 在 `LNV_PROP_OPEN = true` 打开失败时把非 stale 错误写入 `self->ui->prop_refused` 令属性回滚。用例：`ui.pro.combo_box_open_prop_refused_on_failure`。
- **KI-1302**（`02c0387c2`）：`Calendar` 的 `lnv_wcal_watch_midnight_` 距零点超过 1 小时时先定在零点前 1 小时，醒来重排；同步更新 `test_calendar_midnight` 第 1200 行期望（`24h` → `23h`）。用例：`ui.widgets.date.calendar_midnight_dst_spring`。
- **KI-1303**（`d2140865a`）：`lnv_date_time_picker_set_value` 在调用 `lnv_date_time_to_iso` 前先经 `lnv_wdtp_only_shown_` 清零未显示段。用例：`ui.widgets.date.picker_set_value_ignores_unshown`。
- **KI-1304**（`1032f201c`）：`fl_local_name_` 跳过 `bytes == 0u` 或解码后 `name[0] == '\0'` 的 OpenType `name` 记录。用例：`text.font_list.empty_local_name`。
- **KI-1305**（`4d166ea8e`）：`fl_region_` 与审计发现的同源解析器 `src/text/platform_android.c` 的 `and_parse_bcp47_` 均在 1 字符 BCP-47 扩展/私有子标签（`-u-`、`-t-`、`-x-`）处中止扫描，并按 `src/platform/locale.c` 校验地区子标签字符类。用例：`text.font_list.lang_extension_subtags`。
- **KI-1306**（`d144fd979`）：`ComboBox` 的 `lnv_wcb_delegate_create_` 扫描并复用 `panel_node` 已被 `ListView` 销毁的 `st->row_ctxs` 槽位。用例：`ui.pro.combo_box_row_ctxs_reuse_dead_slots`。
- **KI-1307**（`ba7c253be`）：`lnv_wcb_commit_selection_and_text_` 在可编辑模式下先准备好字符串副本与 `LnvWcbValue_` 缓冲再切换 `selected_index`，并在 `LNV_PROP_TEXT` 写入 OOM 时回滚 `selected_index`。用例：`ui.pro.combo_box_editable_select_oom_atomic`。
- **KI-1308**（`ae74d98bd`）：POSIX `collate.c` 检查 `strxfrm_l == (size_t)-1` 返回 `LNV_ERR_IO`（`lnv_collator_sort` 不改动输出、`lnv_collator_compare` 回落 `lnv_str_cmp_natural`），并在 `coll_key_make_`/`coll_list_keys_` 中以 `lnv_add_overflow_size` 防护 `len + 1u`；新增内部测试钩子 `lnv_collate_set_strxfrm_for_test_`。用例：`platform.collate.strxfrm_error`。

## 验证结果

- **Windows Debug**：33 个非 `ui.drag.` 的 `ui.*` 组 `1357 tests, 0 failed`；`LNV_TEST_DERIVED=1`（`ui.scroll.`、`ui.touch.`、`ui.reorder.`、`ui.tabs.`、`ui.widgets.`）`435 tests, 0 failed`；`platform.date_style.` `7 tests, 0 failed`；`platform.collate.` `15 tests, 0 failed`；`text.` `50 tests, 0 failed`。
- **Linux Clang ASan+UBSan+LSan**：33 个非 `ui.drag.` 的 `ui.*` 组 `1357 tests, 0 failed`；`LNV_TEST_DERIVED=1` `435 tests, 0 failed`；`platform.date_style.` `8 tests, 0 failed`；`platform.collate.` `17 tests, 0 failed`；`text.` `51 tests, 0 failed`。
- **Linux GCC Release**：33 个非 `ui.drag.` 的 `ui.*` 组 `1357 tests, 0 failed`；`LNV_TEST_DERIVED=1` `435 tests, 0 failed`；`platform.date_style.` `8 tests, 0 failed`；`platform.collate.` `17 tests, 0 failed`；`text.` `51 tests, 0 failed`。
- **静态 / 单文件合并 / 仓库检查**：全部 18 个改动 `.c` 文件 GCC `-Werror` 语法检查通过；`clangcl-tests.sh` 通过（13 个非 `hb.h`/Android 宏 `.c` 文件）；`gccamal.sh` `rc=0`；`clangamal.sh` 4/4（C/C++17 render2d & full）`rc=0`；`check_abi.py --check` 通过；`known_issues.py check --no-table` 通过（670 条）；`check_registered_tests.py` 通过；`check_repo.py` 通过。
- **未测项**：macOS / iOS（`KI-1300` 的 Apple `lnv_date_cf_has_` 改动与 `"und"` 用例）、Android 真机、`ui.drag.`。
