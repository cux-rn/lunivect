# 2026-12-27 · Neon — 第 8 批审查问题修复（文件监视与菜单，`KI-1280`–`KI-1294`）

- 分支：`neon/scan-fixes-5`（基于 `origin/main` `8cb58242a`）
- 状态：14 项 `done (CI)`，1 项 `blocked`（`KI-1284`，与既有测试 `conformance.app.menu.native_scope` 冲突，决定见下，下一批修）。

## 修复明细

| KI | 概要 | 改动文件 | 新增/更新测试 | 状态 |
| --- | --- | --- | --- | --- |
| KI-1280 | `lnv_mm_clone_level_` 分配前校验 `LNV_MENU_MODEL_MAX_ITEMS - total_items` 与溢出；审计 `src/ui/`、`src/app/` 顺带为 `widget_list_view.c` `lnv_wlv_set_selection_` 补齐 `lnv_mul_overflow_size` | `src/ui/ui_menu_model.c`, `src/ui/widgets/widget_list_view.c` | `ui.workbench.menubar.model_limits` | done (CI) |
| KI-1281 | 界面只读期间换菜单/销毁模型时立即断开 `st->model` 并以 `lnv_ui_late_` 延后收起/销毁下拉菜单，期间忽略按键与点击；`lnv_wmb_fini_` 注销全部下拉/弹出层回调与 `model_late` 消除 UAF | `src/ui/widgets/widget_menu_bar.c` | `ui.workbench.menubar.read_only_model_change` | done (CI) |
| KI-1282 | 在 `lnv_uipop_close_idx_`、`lnv_node_focus`、`lnv_widget_set_text_input*`、`lnv_ui_viewport_set_ime_state_ex_` 统一检查 `ui->ui_destroying`，销毁期间不还焦点、不发 `FOCUS_GAINED`/`POPUP_CLOSED`、不再开启 IME | `src/ui/ui_popup.c`, `src/ui/ui_events.c`, `src/ui/ui_tree.c` | `ui.popup.destroy_ui_while_open`（覆盖全部 13 种弹出层控件） | done (CI) |
| KI-1283 | macOS `fs_watch_macos.c` 改用 `ATTR_CMN_FULLPATH` 并在 `add()` 记录规范完整路径，补齐 `getattrlist` 缓冲长度/偏移/NUL 边界校验，根及祖先改大小写报 `ROOT_GONE`，子项每次事件都校验 | `src/platform/fs_watch_macos.c` | `platform.fswatch.macos_case_rename` | implemented (untested on macOS) |
| KI-1284 | macOS 原生菜单快捷键作用域优先级/禁用项/双键前缀冲突 | — | — | blocked（与既有测试 `conformance.app.menu.native_scope` 冲突，见下文） |
| KI-1285 | Windows `lnv_fsw_be_destroy_` 在 `lnv_thread_join` 完成前绝不关闭 `st->iocp`；`PostQueuedCompletionStatus` 失败时取消在途 I/O 并每毫秒重试直至成功；`fail_post` 改为原子失败次数计数 | `src/platform/fs_watch_win32.c`, `src/platform/fs_watch_internal.h` | `platform.fswatch.win32_post_fails_in_wake`（并更新既有 `win32_post_fails*`） | done (CI) |
| KI-1286 | `lnv_amb_compare_plans_` 在比较外观树前先比较 `id_map`（含 `command_name`），换命令名必定重推菜单并递增 `menu_epoch` | `src/app/app_menu_bridge.c` | `conformance.app.menu.native_command_swap_bumps_epoch` | done (CI) |
| KI-1287 | `lnv_app_menu_bridge_on_activated_` 执行后对 `CHECKBOX` 项写入 `ev->u.app_menu.checked` 并标脏，下次刷新自动纠正系统翻转且避免冗余推送 | `src/app/app_menu_bridge.c` | `conformance.app.menu.native_checked_revert` | done (CI) |
| KI-1288 | Windows `lnv_fsw_win_parse_locked_` 校验缓冲与 `NextEntryOffset` 对齐、`next >= header + name_bytes`、`FileNameLength` 为偶数，不满足则中断并报 `OVERFLOW` | `src/platform/fs_watch_win32.c` | `platform.fswatch.win32_records_malformed` | done (CI) |
| KI-1289 | `MenuBar` 不在栏上时 `Alt+<字母>` 助记键排除 `LNV_MOD_SHIFT` | `src/ui/widgets/widget_menu_bar.c` | `ui.workbench.menubar.alt_shift_not_mnemonic` | done (CI) |
| KI-1290 | 窗口失焦时重置该视口全部 `MenuBar` 的 `Alt` 状态；新增 `lnv_w_menu_bar_key_consumed_` 在 `ui_events.c` 快捷键表消费和弦键时同步清零 | `src/ui/widgets/widget_menu_bar.c`, `src/ui/ui_events.c`, `src/ui/ui_internal.h` | `ui.workbench.menubar.alt_state_blur_and_chord` | done (CI) |
| KI-1291 | `app_menu_bridge.c` 改用无配额上限的 `lnv_uiev_add_internal_cmd_listener_`（并在 `ui_internal.h` 补齐 `LNV_EXTERN_C_BEGIN/END` 以通过 C++17 单文件合并构建）；登记失败不置 `dirty` 避免空转，下次同步重试 | `src/app/app_menu_bridge.c`, `src/app/app_menu_bridge_internal.h`, `src/ui/ui_internal.h` | `conformance.app.menu.native_internal_listener_quota` | done (CI) |
| KI-1292 | 审计全部调用方确认无依赖后，让 `lnv_ui_find_command` 跳过 `ce->destroying`；`widget_menu_bar.c` 移除冗余 `gone` 参数 | `src/ui/ui_events.c`, `src/ui/widgets/widget_menu_bar.c` | `ui.workbench.menubar.destroy_scoped_command_falls_back` | done (CI) |
| KI-1293 | `lnv_fsw_win_is_link_` 改为三态（`NO`/`YES`/`UNKNOWN`）；`UNKNOWN` 时不遍历目录并进入重试，重试耗尽后报 `OVERFLOW` | `src/platform/fs_watch_win32.c` | `platform.fswatch.win32_is_link_unknown` | done (CI) |
| KI-1294 | Linux `IN_DELETE_SELF`/`IN_UNMOUNT`/`IN_IGNORED` 下 `lnv_fsw_lin_rel_path_` 失败时仍调用 `lnv_fsw_lin_drop_(w, lr, dir, true)` 释放节点与 `wd` 并报一次 `OVERFLOW` | `src/platform/fs_watch_linux.c`, `src/platform/fs_watch_internal.h` | `platform.fswatch.linux_deep_move_delete_unwatches` | done (CI) |

## `KI-1284` 的决定（Claude，2026-12-27）：下一批修

规格原文“停用的、不在作用域里的都不给快捷键”和既有测试 `conformance.app.menu.native_scope` 冲突：离开作用域就要重做整份 `NSMenu`，灰色的项也不再显示快捷键。采用方案 B：

- 能用的项先问快捷键表“现在按这个键会执行哪个命令”，是它才给；有双键组合以这个键开头时谁都不给。
- 停用的、不在作用域里的项，只有在这个键现在没有别的命令要、也不是双键组合的开头时，才留着快捷键（灰色）。

`native_scope` 不改。

## 审查时改的（Claude）

- `KI-1291`：没有内存登记监听器时，原来要等焦点换了才会再试，这之前菜单是空的或者不更新。现在每次轮询只补登记，登记上以后重做一次菜单。
- `KI-1288`：扩展记录也只要求 4 字节对齐（Windows 只保证这么多），先拷出固定部分再读，不会把正常的记录当成坏的。
- `KI-1283`：有多个硬链接的文件，系统可能答另一个名字的路径，不能因此报“删除了”；路径太长、没法比的时候也不报。用例 `platform.fswatch.macos_hard_link`。
- `platform.fswatch.linux_deep_move_delete_unwatches` 约 1% 会失败（CI 上碰到）：应用自己列目录期间，移动会报成“删除 + 新建”，用例没有等它结束。现在先 `tfsw_settle_`，重复 1900 次 0 失败。新用例要移动目录时都要先等。
- `lnv_ui_destroy` 的注释写明：还开着的弹出层不发 `LNV_UI_EVENT_POPUP_CLOSED`。

## 验证记录

- Windows Debug：全部 33 个非 `ui.drag.` 的 `ui.*` 组 1342 tests / 0 failed；`LNV_TEST_DERIVED=1 ui.widgets.` 166 / 0；`app.menu.` 5 / 0；`conformance.app.menu.` 15 / 0；`platform.fswatch.` 46 / 0。
- Linux Clang ASan+UBSan+LSan：全部 33 个非 `ui.drag.` 的 `ui.*` 组 1342 / 0；`LNV_TEST_DERIVED=1 ui.widgets.` 166 / 0；`app.menu.` 5 / 0；`conformance.app.menu.` 15 / 0；`platform.fswatch.` 45 / 0。
- Linux GCC Release：全部 33 个非 `ui.drag.` 的 `ui.*` 组 1342 / 0；`LNV_TEST_DERIVED=1 ui.widgets.` 166 / 0；`app.menu.` 5 / 0；`conformance.app.menu.` 15 / 0；`platform.fswatch.` 45 / 0。
- 静态与单文件构建：`gccsyn.sh`（全部修改 `.c`）`rc=0`，`clangcl-tests.sh` `all clean`，`gccamal.sh` `rc=0`，`clangamal.sh` 4/4 `rc=0`（C/C++17 render2d & full），`check_abi.py --check` PASS，`known_issues.py check --no-table` PASS（630 entries），`check_registered_tests.py` PASS，`check_repo.py` PASS。
- macOS CI（Debug、Release）全部通过，包括 `macos_case_rename` 和 `macos_hard_link`。没有在真的 Cocoa 菜单上试过。
