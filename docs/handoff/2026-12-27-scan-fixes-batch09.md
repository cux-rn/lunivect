# 交接：第 9 批解析器、布局与原生菜单快捷键修复（`neon/scan-fixes-6`）

- **日期**：2026-12-27
- **分支**：`neon/scan-fixes-6`（基于 `origin/main`）
- **作者**：Neon（待 Claude 审查）

## 本批处理的问题

| KI / 条目 | 状态 | 改动摘要与用例 |
|---|---|---|
| **KI-1309** | fixed | 统一 `InstScope_` 构造与节点保存辅助（`inst_scope_from_outer_` / `inst_scope_from_node_` / `inst_node_save_scope_`），全路径保留 `param_raw_doc` / `param_raw_val_idxs`（含 `Repeat`、`Slot` 与绑定 `fallback`）；用例 `layout.runtime.ki1309_deferred_params_in_repeat_slot_fallback`。 |
| **KI-1310** | fixed | `lnvl_sema.c` 拒绝模板根 `Slot` 与 `Repeat` 直接子 `Slot`（`LNVL3007`），支持组件调用子节点 `slot = "name"`（复用既有 `slot_name_str`，`.lnvlb` 零格式变更）；`layout_runtime.c` 改为任意深度 `LnvLayoutCallerFrame_` 链并递归展开转发/具名插槽；同步更新 `RFC-0015`、`04-layout-workflow.md`、`SKILL.md`；用例 `layout.sema.slot_placement_and_named_target`、`layout.runtime.ki1310_forwarded_slots_and_named_slots`。 |
| **KI-1311** | fixed | `inst_apply_widget_attrs_` 中途失败不再把 `ui_bind_sub == 0` 的半初始化槽位挂进链表，节点名在 `add_class`/`set_theme` 成功后设置且失败时回滚，部分事件订阅清理，保证失败后 `retranslate` 不出错且重试同一补丁成功；同步更新 `RFC-0015` §6.3 #7 与 `include/lunivect/layout.h`；用例 `layout.runtime.ki1311_apply_patch_failure_hygiene_and_retry`。 |
| **KI-1312** | fixed | `lnv_layout_instance_set_model` 遇错继续遍历整棵树、返回第一个错误、排空延迟队列，失败的槽位用 `fallback`，传 `NULL` 时双向绑定回到 `fallback` 并更新 `fallback_hash`；同步更新 `include/lunivect/layout.h`；用例 `layout.runtime.ki1312_set_model_full_traversal_and_null_twoway_fallback`。 |
| **KI-1313** | fixed | `src/core/json_read.c` 解析时直接由十进制文本判定是否为精确整数及 `|v| <= 2^53` 并记入 `LnvJsonValue.len` 标志位（零内存增量）；`tests/unit/test_json.c` 新增 16 项边界检查并将 `"1e-400"` 断言由 `LNV_OK/0` 改为 `LNV_ERR_INVALID_DATA`；`tests/fuzz/fuzz_json_read.c` 增加精确大整数对照检查。 |
| **KI-1314** | fixed | 第 1 部分：`sema_val_eq_` 不再将 `LNVL_VALP_THEME_TOKEN` 当作静态相等，热重载一律重新求值（用例 `layout.runtime.ki1314_hot_reload_theme_token`）。第 2 部分：`kept` 改查 `!prep[j].skip` 会破坏既有 `layout.runtime.ki1065_unknown_enum_and_type_mismatch_skipped`，见下面“审查后的修改”。 |
| **KI-1315** | fixed | `comp_eval_params_` 在 `eval_depth` 保护下传播错误并在回调后检查 `destroying || destroy_pending`，失败时释放参数数组（`title = bind "..."` 按规划留给 `RFC-0044`）；用例 `layout.runtime.ki1315_comp_eval_params_error_and_destroy`。 |
| **KI-1316** | fixed | `lnv_layout_instantiate` 入口调用 `lnv_ui_mutable_`，只读阶段返回 `LNV_ERR_PRECONDITION` 且不留任何登记；同步更新 `include/lunivect/layout.h`；用例 `layout.runtime.ki1316_instantiate_read_only_precondition`。 |
| **KI-1317** | fixed | 抽出共用 `repeat_fetch_item_key_`：`get(kpath)` 后检查实例销毁，NULL 字符串指针按 `""` 处理；单子容器先离树构建新子项再替换，失败保留旧子项；用例 `layout.runtime.ki1317_repeat_key_destroy_null_and_single_child`。 |
| **KI-1318** | fixed | `lnvl_sema_values.c` 新增共用 `sema_f64_to_f32_` / `sema_read_number_f32_` / `parse_f32_slice_`，全部 float 读入统一检查 `|d| <= FLT_MAX`；用例 `layout.sema.float_overflow`。 |
| **KI-1319** | fixed | `lnvl_sema_values.c` 编译时拒绝倒序渐变色标、网格轨道 `max < min` 及 `group` 超过 64 KiB；用例 `layout.sema.brush_and_tracks_validation`。 |
| **KI-1320** | fixed | `lnvl_sema_values.c` 与 `layout_doc.c` 拒绝 `Theme.tokens` 的 `nil`、自引/后引及无 `base` 引用内置令牌，并支持引用同一主题前面已定义的令牌；用例 `layout.sema.theme_tokens_rules`、`layout.runtime.ki1320_theme_tokens_earlier_ref`。 |
| **KI-1321** | fixed | `tr()` 参数继承外层 `allow_bind` 且禁止嵌套 `tr()`；内联 `style` 拒绝 `nil`；确认 `local_theme` 为每实例独立分配并把参数作用域传入 `lnv_layout_build_theme_from_block_`；用例 `layout.sema.tr_and_inline_style_rules`、`layout.runtime.ki1321_inline_style_param`。 |
| **KI-1322** | fixed | `src/core/url.c` 在 Windows 规则下拒绝 `file://localhost//server/share/...`（`LNV_ERR_INVALID_ARGUMENT` / `LNV_ERR_UNSUPPORTED`），POSIX 规则不变；更新 `tests/unit/test_url.c`。 |
| **KI-1323** | fixed | `tools/lnvl-widgets/lnvl_widgets_json.c` 在跨控件/跨文件出现同名属性但 `inherits` 或 `attached` 不一致时报错；用例 `layout.widgets_json.errors`。 |
| **误报 #15** | fixed（文档） | 代码不变，`include/lunivect/core/mime.h` 注释明确为 “C0 control characters other than ...” 并重新生成 `docs/api/reference/core.md`。 |
| **KI-1284**（方案 B） | fixed | `src/ui/ui_keymap.c` 新增内部首键查询 `lnv_ui_keymap_resolve_first_stroke_` 与 `lnv_ui_keymap_gen_`，按键派发与 `src/app/app_menu_bridge.c` 共用；修复 `lnv_amb_cmd_listener_` 不过滤菜单外命令变更并在 `flush` 检查 `keymap_gen`；`conformance.app.menu.native_scope` 保持不动并通过；新增 4 个用例 `app.menu.ki1284_shortcut_inner_scope_wins`、`app.menu.ki1284_shortcut_disabled_does_not_steal`、`app.menu.ki1284_shortcut_chord_prefix_blocks_single`、`conformance.app.menu.ki1284_shortcut_focus_and_keymap_refresh`（`KI-1284.md` 位于第 8 批分支，本分支未重复新建以避免合并冲突）。 |

## 验证范围与未测平台

- Windows Debug（MSVC）：非 drag 全部 33 组 `ui.*`（1363 项）、`LNV_TEST_DERIVED=1` 5 组（432 项）、`lnv_unit_tests`（`json.` 19、`url.` 10、`mime.` 5）、`lnv_layout_sema_tests`（31）、`lnv_layout_runtime_tests`（117）、`lnv_layout_lsp_tests`（15）、`lnv_app_tests`（`app.menu.` 8、`conformance.app.menu.` 13）、`lnv_guide_examples_c/cpp`、`lnv_fuzz_json_read_replay`（Debug & Release）。
- Linux WSL（Clang ASan+UBSan+LSan 与 GCC Release）：同上全部 UI / Unit / Layout / App.Menu 套件 0 失败、0 泄漏。
- Linux WSL libFuzzer（各 60 秒）：`json_read`、`url`、`widgets_json`、`layout_syntax`、`layout_binary`、`layout_bind`、`layout_sema_inc`、`lnvl_lsp` 全部 0 崩溃，加 `mime`、`json_write`、`keymap_json` 语料回放。
- 静态与仓库检查：`gccsyn.sh`、`clangcl-tests.sh`、`gccamal.sh`、`clangamal.sh`、`check_repo.py`、`check_abi.py --check`、`known_issues.py check --no-table`、`check_registered_tests.py` 全部通过。
- 未测平台：macOS、Android、iOS；未运行 `ui.drag`。

## 审查后的修改（Claude，2026-12-28）

- **KI-1314 第 2 部分**：采用方案 B。跳过的属性保持现有的值，并记住它，以后的文档不再写它时清除。
- **KI-1317**：单子容器里的新行改为在原位做。原来的做法是先离开树做好再挂上去，这时取不到所在子树的主题，颜色按默认主题算（规格是 Claude 给的，写错了）。
- **KI-1310**：子节点找不到插槽时编译报错；`Repeat` 上也能写 `slot`；`Slot` 自己写 `slot` 时提示怎么改。
- **KI-1284**：命令的快捷键在 macOS 菜单里显示不了时（两次按键的组合），“退出”“设置”“隐藏”仍给系统习惯的那个键，除非那个键现在会做别的事。
