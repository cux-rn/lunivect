# 2026-12-22 — `T5-WB-01` 工作台基础设施 PR 1（命令扩展、自定义图标与多键位）

- **分支**：`neon/T5-WB-01-cmd-icons-keymap`（已合并 `origin/main` 至 `6856c7bfe`）
- **规范**：`RFC-0028` §1.2–§1.4、§4、§10、§11 PR 1
- **状态**：`in progress`（PR #421 审查意见 11 项阻塞 + 非阻塞 #1–#4 已全部修复，待 CI 与复审）

## 初版改动摘要

- **命令尾扩展与监听（`include/lunivect/ui.h`、`include/lunivect/ui_workbench.h`、`src/ui/ui_events.c`、`src/ui/ui_registry.c`）**：
  - `LnvCommandDesc` 尾部向后兼容追加 `shortcut_second`、`icon_name`、`checkable`、`checked`、`radio_group`、`category`（经 `LNV_DESC_HAS` 读取，兼容旧 `size`）；
  - 强校验 UTF-8、控制字符（`<0x20`/`0x7F`）、字节上限（`name`/`label <= 256B`，其余 `<= 128B`）、`LNV_UI_MAX_COMMANDS = 4096u`、`shortcut_second` 依赖 `shortcut.key`、`radio_group` 依赖 `checkable`；
  - 同 `(scope, radio_group)` 原子互斥（先收集并清除兄弟 `checked`，再触发监听通知）；
  - 新增 `lnv_ui_command_{set_checked,is_checked,set_label,set_icon,get_info,count,enumerate,add_listener,remove_listener}`；`enumerate` 按稳定注册序号 `reg_seq` 排序；`DESTROYED` 通知期间保留只读 `get_info` 且通过 `destroying` 防止重入二次销毁；监听器经 `cmd_listener_dispatch_depth` + `callback_depth` 延迟压缩确保重入安全；
  - 注册内置 UI 事件 `LNV_UI_EVENT_KEY_CHORD_PENDING (25u)` 与 `LNV_UI_EVENT_KEY_CHORD_CANCELLED (26u)`。
- **自定义图标注册（`src/ui/ui_icons.c`）**：
  - 实现 `lnv_ui_icon_{register,unregister,exists}`（矢量路径与直通 Alpha RGBA8 位图深拷贝、上限校验、同名覆盖内置图标、注销恢复内置、位图惰性上传并在 GPU 设备丢失恢复后按 `device_generation` 自动重建）；
  - 将 11 个内置控件文件统一切换至 `lnv_ui_icon_draw_`。
- **多键位与两段连按状态机（`src/ui/ui_keymap.c`）**：
  - 支持每命令 `0..4` 键位覆盖（`count == 0` 显式解绑）、未注册命令延迟生效与无损保存、按首段 `(key, mods)` 构建 $O(1)$ 哈希索引、作用域重叠与 `EXACT`/`PREFIX` 冲突检测；
  - `PENDING_CHORD` 在控件/弹层之前拦截第二段：`Esc`/不匹配/超时/失焦/IME 均按契约取消回 `IDLE` 并派发对应原因；第二段消费同步抑制随后的 `TEXT_INPUT`；
  - 队列前瞻实现欧洲 Windows AltGr 抑制快捷键；
  - `lnv_ui_keymap_{save,load}_json` 复用 `core_json_internal`，严格上限与失败原子性；
  - 通知路径先拷贝匹配 `LnvCommand` 句柄再回调，避免悬空。
- **Fuzz 与生成物**：
  - `tests/fuzz/fuzz_keymap_json.c` 及语料（本轮新增 `tests/fuzz/corpus/keymap_json/nul_cmd.json`），接入 `tests/CMakeLists.txt` 与 `.github/workflows/ci.yml`；
  - 已纳入 `tests/cpp/header_cpp.cpp`、`tests/cpp/all_unity.cpp`、`tools/amalgamate/amalgamate.py`；
  - 已重生成 `docs/api/reference/`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。

## PR #421 审查修订（2026-12-22）

### 11 项阻塞问题

1. **CI 无结果**：已合并 `origin/main`（`6856c7bfe`）并重跑 `tools/docs/api_reference.py --out docs/api/reference` 解决 `docs/api/reference/README.md` 冲突。
2. **IME 组合中途失焦/移焦/销毁导致快捷键永久失效**：`ui_events.c` / `ui_internal.h` 新增 `ime_composing_gen` 与 `ime_composing_node`；`lnv_ui_keymap_on_key_down_` 校验会话代数、焦点节点 ID 及节点存活，任一不匹配即清除 `ime_composing`。
3. **位图图标首帧空白 / 替换或设备恢复后首帧不更新**：`ui_icons.c` 新增 `lnv_ui_icons_prepare_render_`，在 `lnv_ui_update` 末尾（`lnv_render2d_begin` 之前）预上传/按 `device_generation` 重建全部位图图标；注册/注销置 `icons_dirty_gpu = true`；兜底绘制路径也标 `LNV_UI_DIRTY_RENDER`。
4. **键位文件往返与上限**：`','` 序列化为 `"Comma"`（解析仍兼容旧 `"Primary+,"` 与 `"Ctrl+K, ,"`）；scancode 键（F13、KP_ENTER 等）序列化为 `"Sc<N>"`；非 ASCII Unicode（如 `0x00F6`）序列化为 `"U%04X"`（不含 `'+'` 以免与分隔符冲突）；不支持的键在 `set_user` 拒绝；`lim.max_nodes` 提至 `32768u`、`max_arena` 提至 `4 MiB`（覆盖 `2048×4` 往返）。
5. **JSON `\u0000` 命令名导致错误大小释放**：`cmd_s` 与键串均同时检查 `memchr(..., '\0', len) == NULL` 与 `strlen(...) == len`；崩溃样本写入 `tests/fuzz/corpus/keymap_json/nul_cmd.json`。
6. **按键自动重复未处理**：`ui_keymap.c` 在 `PENDING` 态吞掉自动重复按键；第二段被消费后记录 `suppress_repeat_key`，持续吞掉该键重复事件及其 `TEXT_INPUT`，直到 `KEY_UP` 或按下其他非重复键。
7. **`TEXT_INPUT` 抑制吃掉后续无按键输入文字**：`KEY_UP` 清除 `suppress_text_active`，`ui_events.c` 同时加 50 ms 时间戳窗口限制。
8. **`PENDING` 态下 AltGr 字符未取消连按**：AltGr 旁路仅在 `!ui->chord_pending` 时生效；`PENDING` 态按不匹配取消并消费按键与文字。
9. **改键/解绑/两段键后菜单仍显示旧快捷键**：`lnv_uiev_command_info_` 与 `widget_menu.c` 的 `lnv_wmenu_item_shortcut_` 改查 `lnv_ui_keymap_get_effective` + `lnv_ui_keymap_format_chord`（C++17 兼容，无复合字面量）。
10. **命令销毁后监听器仍收到非 `DESTROYED` 事件**：`lnv_uiev_notify_cmd_change_` 在每次调用监听器前检查 `ce == NULL || ce->destroying`，非 `DESTROYED` 通知立即中止。
11. **测试强度与变异检查**：补充 `r73_ime_abandon`、`r73_icon_pixels`（真实 GPU 首帧像素回读）、`r73_keymap_roundtrip_and_nul`（全 `LNV_KEY_*`、`0x21..0x7E`、F13、KP_ENTER、`0x00F6`、`2048×4`、`\u0000`）、`r73_repeat_text_altgr_pending`、`r73_menu_destroy_order_and_nb`（含 `get_info` `size` 校验、跨 scope radio `set_checked` 与 NB#1–#4）。

### 非阻塞问题

- **#1 超时不看事件时间戳**：`lnv_ui_keymap_on_key_down_` 使用 `ev->timestamp_ns` 与 `chord_deadline_ns` 比较；`lnv_ui_tree.c` 将 `lnv_ui_keymap_flush_timeout_` 移到 `lnv_uiev_process_queue_` 之后。
- **#2 改启用状态重建全量索引**：`lnv_ui_command_set_enabled` 不再调用 `lnv_ui_keymap_mark_dirty_`；`km_rebuild_index_` 改用 $O(1)$ 覆盖表哈希并移除缓存的 `enabled`；`km_notify_all_named_` 在无监听器时跳过快照。
- **#3 重建索引 OOM 后快捷键永久失效**：`km_rebuild_index_` 失败时保留原索引与 `index_dirty = true`（检查 `lnv_vec_push` 返回值）。
- **#4 `load_json` 广播所有命令的 `SHORTCUT`**：改为 `km_notify_changed_overrides_` 仅通知生效键位真正改变的命令。
- **#5–#13**：已登记至 `TECH_DEBT.md`（`TD-031`）；`TASKS.md` 中 `T5-WB-01` 状态已更新为 `in progress`。

## 修复前失败输出摘要（`D:/LnvBuild/neon/logs/wb01_fail_before.txt`）

```text
  FAIL ui.workbench.r73_ime_abandon (tests/ui/test_workbench_p1.c:950): rec.count == 3u (0 vs 3)
  FAIL ui.workbench.r73_ime_abandon (tests/ui/test_workbench_p1.c:973): rec.count == 3u (0 vs 3)
  FAIL ui.workbench.r73_icon_pixels (tests/ui/test_workbench_p1.c:1104): px[0] > 200u && px[1] < 40u && px[2] < 40u
  FAIL ui.workbench.r73_icon_pixels (tests/ui/test_workbench_p1.c:1111): px[2] > 200u && px[0] < 40u && px[1] < 40u
  FAIL ui.workbench.r73_icon_pixels (tests/ui/test_workbench_p1.c:1118): px[2] > 200u && px[0] < 40u && px[1] < 40u
  FAIL ui.workbench.r73_icon_pixels (tests/ui/test_workbench_p1.c:1127): px[1] > 200u && px[0] < 40u && px[2] < 40u
  FAIL ui.workbench.r73_icon_pixels (tests/ui/test_workbench_p1.c:1134): px[0] > 200u && px[1] < 40u && px[2] < 40u
  FAIL ui.workbench.r73_keymap_roundtrip_and_nul (tests/ui/test_workbench_p1.c:1190): lnv_ui_keymap_load_json(...) returned -18
  FAIL ui.workbench.r73_keymap_roundtrip_and_nul (tests/ui/test_workbench_p1.c:1204): lnv_ui_keymap_save_json(...) returned -1
  lunivect panic: tracking allocator: free size/alignment does not match the allocation (src/core/alloc.c:185)
  FAIL ui.workbench.r73_repeat_text_altgr_pending (tests/ui/test_workbench_p1.c:1341): clog.pending_cnt == 1u (3 vs 1)
  FAIL ui.workbench.r73_repeat_text_altgr_pending (tests/ui/test_workbench_p1.c:1342): clog.cancel_cnt == 0u (3 vs 0)
  FAIL ui.workbench.r73_repeat_text_altgr_pending (tests/ui/test_workbench_p1.c:1354): r_kk.count == 0u (2 vs 0)
  FAIL ui.workbench.r73_repeat_text_altgr_pending (tests/ui/test_workbench_p1.c:1369): tlog.count == 1u (0 vs 1)
  FAIL ui.workbench.r73_repeat_text_altgr_pending (tests/ui/test_workbench_p1.c:1391): clog.cancel_cnt == 1u (0 vs 1)
  FAIL ui.workbench.r73_repeat_text_altgr_pending (tests/ui/test_workbench_p1.c:1394): r_kc.count == 0u (1 vs 0)
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1504): out_sc.key == (LnvKey)'d' (115 vs 100)
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1507): out_sc.key == LNV_KEY_UNKNOWN (115 vs 0)
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1518): dlog.seq_count == 1u (2 vs 1)
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1530): dlog.seq_count == 1u (2 vs 1)
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1550): scc.count == 1u (4 vs 1)
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1562): lnv_ui_command_get_info(..., &small_ci) == LNV_ERR_INVALID_ARGUMENT (0 vs -1)
```

## 变异检查结果表

| 变异项 | 结果 | 捕获测试 / 说明 |
| :--- | :--- | :--- |
| M1: radio scope ignored (set_checked) | CAUGHT | 消歧并补跨 scope `set_checked` 后捕获：`r73_menu_destroy_order_and_nb` (`test_workbench_p1.c:1574`) |
| M2: get_info ignores caller size | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` |
| M3: cmd listener fires after destroy | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` |
| M4: set_enabled marks index dirty | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` |
| M5: IME composing ignores session gen | REDUNDANT | `ime_composing_node.id != ui->focused_node.id` 同层拦截（纵深防御） |
| M6: repeat ignored in PENDING removed | CAUGHT | `ui.workbench.r73_repeat_text_altgr_pending` |
| M7: AltGr bypassed in PENDING | CAUGHT | `ui.workbench.r73_repeat_text_altgr_pending` |
| M8: key up does not clear suppress_text | REDUNDANT | 50 ms 时间戳窗口同层拦截（纵深防御） |
| M9: event timestamp ignored on chord timeout | CAUGHT | `ui.workbench.r73_repeat_text_altgr_pending` |
| M10: index_dirty cleared on OOM | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` |
| M11: load_json notifies all commands | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` |
| M12: NUL check removed on cmd_s | CAUGHT (成对) | 仅去 `memchr` 由紧随的 `strlen != cmd_len` 拦截；同时去掉两者则复现崩溃/超时 |
| M13: Comma format broken in JSON | REDUNDANT | 解析器仍兼容旧 `"Primary+,"` 格式 |
| M14: format_chord separator wrong | CAUGHT | `ui.workbench.r73_keymap_roundtrip_and_nul` |
| M15: JSON max_nodes too small (16384) | CAUGHT | `ui.workbench.r73_keymap_roundtrip_and_nul` |
| M16: reset_user(name) no-op | CAUGHT | `ui.workbench.r73_keymap_roundtrip_and_nul` |
| M17: pure modifier cancels chord | CAUGHT | 测试改传 `LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT)` 后捕获：`r73_repeat_text_altgr_pending` |
| M18: default timeout 15s | CAUGHT | `ui.workbench.r73_repeat_text_altgr_pending` |
| M19: bitmap pre-upload disabled | CAUGHT | `ui.workbench.r73_icon_pixels` (`test_workbench_p1.c:1102`) |
| M20: tintable flag inverted | CAUGHT | `ui.workbench.r73_icon_pixels` (`test_workbench_p1.c:1102`) |
| M21: vector icon skipped | CAUGHT | `ui.workbench.r73_icon_pixels` (`test_workbench_p1.c:1149`) |
| M22: device gen ignored on icon upload | CAUGHT | `ui.workbench.r73_icon_pixels` (`test_workbench_p1.c:1116`) |
| M23: unregister no-op | CAUGHT | `ui.workbench.custom_icons` (`test_workbench_p1.c:61`) |
| M24: menu uses default shortcut | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` |

总计：24 项中 20 项单点/消歧直接捕获（含 `M12` 成对移除崩溃），其余 4 项（`M5`、`M8`、`M13` 及单点 `M12`）属纵深防御或向后兼容兜底。

- **注**：改动了 `.github/workflows/ci.yml` 的 fuzz 列表，审定通过后需由审查者手动合并。
- **本机验证（Windows Clang 21）**：
  - `lnv_ui_tests ui.workbench. ui.events ui.core ui.widgets. ui.pro.`：`159 tests, 0 failed`（含 `4096` 命令 500 次按键派发 `1.06 ms`）；
  - `lnv_fuzz_keymap_json_replay`：`replayed 4 inputs`，exit 0（含 `nul_cmd.json`）；
  - `lnv_header_cpp`、`lnv_all_cpp_unity`：构建通过；
  - `tools/checks/check_abi.py --check`：`719 baseline functions, 1071 baseline constants, 319 experimental types`，exit 0；
  - `tools/checks/check_repo.py`（带 `LNV_DXC` 与 `LNV_SPIRV_CROSS`）：`Repository checks passed.`，exit 0；
  - `tools/amalgamate/amalgamate.py --profile full --check-reproducible`：`two runs are identical (2519 files)`，exit 0。
- **未在本机验证**：macOS、iOS、Android、Metal、GLES3、TSan、共享库导出（交由 CI 覆盖）。

## PR #421 第 075 轮复审修订（2026-12-22，第 3 次修订）

全部 5 项阻塞与非阻塞 #1 均已先写失败测试（`D:/LnvBuild/neon/logs/wb01_r75_fail_before.txt`）、最小修复并完成 12/12 定向变异检查：

1. **阻塞 1（按住第二段重复键仍作用到控件）**：
   - `src/ui/ui_events.c`：在 `LNV_EVENT_KEY_DOWN` 派发给弹层与控件**之前**拦截 `ev->u.key.repeat && ui->suppress_repeat_key_active && ev->u.key.key == ui->suppress_repeat_key`，同步刷新文字抑制并 `break`；
   - `src/ui/ui_keymap.c`：`Esc` 取消 `PENDING` 连按时也登记 `suppress_repeat_key`。
2. **阻塞 2（预上传全部位图图标占满图集）**：
   - `src/ui/ui_icons.c` / `src/ui/ui_internal.h`：为 `LnvUiIconEntry_` 增加 `needed_gpu` 与 `upload_failed_logged`，仅预上传真正被控件测量/排布/树扫描用到的位图（替换时保留 `needed_gpu`）；在 `widget_basic.c`、`widget_menu.c`、`widget_tab_view.c` 的 `measure` 中调用 `lnv_ui_icon_mark_needed_`；新注册位图触发单次树扫描（`icons_need_rescan`）；单个图标上传失败时**只记一次错误日志并继续处理其余图标**（不再提前 `return`）。
3. **阻塞 3（`"Ctrl++, A"` 等首段为 `+` 的两段键位往返失败）**：
   - `src/ui/ui_keymap.c`：`km_parse_chord_str_` 判定逗号前 `+` 是否本身为字面量键（位于段首或前接 `+`），若是则将逗号作为段分隔符；同时保留 `"Ctrl+,"` 与 `"Ctrl+K, ,"` 兼容并拒绝非法尾逗号（如 `"Ctrl+K, A,"`）。
4. **阻塞 4（`lnv_ui_command_get_info` 拒绝较小 `size`）**：
   - `src/ui/ui_events.c`：恢复 RFC-0021 §4.2 第 ② 类规则，仅拒绝 `out_info->size < sizeof(uint32_t)`，按 `min(out_info->size, sizeof(tmp))` 拷贝并保留调用方 `size`；
   - `tests/ui/test_workbench_p1.c`：改为验证 `size = 3u` 返回 `INVALID_ARGUMENT`、`size = offsetof(LnvCommandInfo, default_second)` 返回 `LNV_OK` 且前导字段正确、尾部 `0xA5` 哨兵未被改写。
5. **阻塞 5（弱测试与未用输出）**：
   - 删除 `lnv_uiev_command_info_` 未使用的 `out_shortcut` 参数（`ui_events.c`、`ui_internal.h`、`widget_menu.c`）；
   - 增加只读内部访问器 `lnv_wmenu_item_displayed_shortcut_`，测试真实 `MenuItem` 显示文字（默认 `"Ctrl+S"` / 改键 `"Ctrl+D"` / 解绑 `""` / 两段 `"Ctrl+K, Ctrl+C"`）；并在 `widget_menu.c` 解绑时清零 `st->shortcut_buf`、在 `ui_keymap.c` 键位变更时调用 `km_mark_menus_dirty_` 标记 `Menu` / `MenuItem` 的 `MEASURE | RENDER` 脏位（同步修复非阻塞 #4）；
   - 补齐测试：IME 组合期间拦截快捷键、`M5`（`ime_composing_gen` 会话代数比较：移焦按钮再回同输入框 `Ctrl+S` 必须执行）、`M8`（`timestamp_ns == 0` 时 `KEY_UP` 清除文字抑制）、第二段在控件之前拦截（`TextField` 上 `Ctrl+K Backspace`）。
6. **非阻塞 #1（超时与下一按键同帧）**：
   - `src/ui/ui_events.c`：在 `LNV_EVENT_KEY_DOWN` 派发给控件之前用 `ev->timestamp_ns` 取消已过期的 `PENDING` 连按，确保延迟后的 `Ctrl+A` 正常进入聚焦 `TextField` 而不是被全局命令抢占。
7. **非阻塞 #2–#11**：已登记至 `TECH_DEBT.md` `TD-031`。

### 第 075 轮修复前失败输出摘要（`D:/LnvBuild/neon/logs/wb01_r75_fail_before.txt`）

```text
  FAIL ui.workbench.r73_menu_destroy_order_and_nb (tests/ui/test_workbench_p1.c:1567): lnv_ui_command_get_info(env.ui, c1, &small_ci) returned -1
  FAIL ui.workbench.r75_repeat_widgets_and_nb1 (tests/ui/test_workbench_p1.c:1757): strcmp(wb_get_text_(env.ui, tf), "important") == 0
  FAIL ui.workbench.r75_repeat_widgets_and_nb1 (tests/ui/test_workbench_p1.c:1775): strcmp(wb_get_text_(env.ui, tf), "important") == 0
  FAIL ui.workbench.r75_repeat_widgets_and_nb1 (tests/ui/test_workbench_p1.c:1823): btn_clicks == 0u (5 vs 0)
  FAIL ui.workbench.r75_repeat_widgets_and_nb1 (tests/ui/test_workbench_p1.c:1840): lnv_uipop_is_open_(env.ui, menu)
  FAIL ui.workbench.r75_repeat_widgets_and_nb1 (tests/ui/test_workbench_p1.c:1859): r_all.count == 0u (1 vs 0)
  FAIL ui.workbench.r75_repeat_widgets_and_nb1 (tests/ui/test_workbench_p1.c:1860): strcmp(wb_get_text_(env.ui, tf), "Z") == 0
  FAIL ui.workbench.r75_icon_atlas_and_plus_chords (tests/ui/test_workbench_p1.c:1909): lnv_ui_keymap_load_json(env.ui, sb.data, sb.len) returned -18  (x16)
  FAIL ui.workbench.r75_icon_atlas_and_plus_chords (tests/ui/test_workbench_p1.c:1922): lnv_ui_keymap_load_json(env.ui, k_legacy_plus, ...) returned -18
  FAIL ui.workbench.r75_icon_atlas_and_plus_chords (tests/ui/test_workbench_p1.c:1928): lnv_ui_keymap_load_json(env.ui, k_bare_plus, ...) returned -18
  [error] core: LNV_ERR_LIMIT_EXCEEDED: lnv_render2d_image_create: atlas full for 256x256 image  (x2)
  FAIL ui.workbench.r75_menu_text_m5_m8_and_ime (tests/ui/test_workbench_p1.c:2063): strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+D") == 0
  FAIL ui.workbench.r75_menu_text_m5_m8_and_ime (tests/ui/test_workbench_p1.c:2068): strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "") == 0
  FAIL ui.workbench.r75_menu_text_m5_m8_and_ime (tests/ui/test_workbench_p1.c:2076): strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+K, Ctrl+C") == 0
```

（注：`r75_menu_text_m5_m8_and_ime` 原测试第 2140 行因 bubble 监听器位于 `TextField` 消费之后而报错，已修正为断言 `wb_get_text_(env.ui, tf)`。）

### 第 075 轮定向变异检查（`PRE_CLEAN: PASS` / `CLEAN: PASS`，12/12 捕获）

| 变异项 | 结果 | 捕获测试 |
| :--- | :--- | :--- |
| `R75-B1-repeat-before-dispatch` | CAUGHT | `ui.workbench.r75_repeat_widgets_and_nb1` (4 checks) |
| `R75-B1-esc-suppress-repeat` | CAUGHT | `ui.workbench.r75_repeat_widgets_and_nb1` (1 check) |
| `R75-B2-skip-unused-bitmaps` | CAUGHT | `ui.workbench.r75_icon_atlas_and_plus_chords` (1 check) |
| `R75-B3-plus-comma-sep` | CAUGHT | `ui.workbench.r75_icon_atlas_and_plus_chords` (21 checks) |
| `R75-B4-get-info-size` | CAUGHT | `ui.workbench.r73_menu_destroy_order_and_nb` (`line 1570: returned -1`) |
| `R75-B5-menu-uses-effective` | CAUGHT | `ui.workbench.r75_menu_text_m5_m8_and_ime` (3 checks) |
| `R75-B5-menu-two-chord-full` | CAUGHT | `ui.workbench.r75_menu_text_m5_m8_and_ime` (1 check) |
| `R75-B5-ime-composing-blocks` | CAUGHT | `ui.workbench.r75_menu_text_m5_m8_and_ime` (2 checks) |
| `R75-B5-second-chord-before-widget` | CAUGHT | `ui.workbench.r75_repeat_widgets_and_nb1` (8 checks) |
| `R75-M5-ime-session-gen` | CAUGHT | `ui.workbench.r75_menu_text_m5_m8_and_ime` (2 checks) |
| `R75-M8-keyup-clears-suppress` | CAUGHT | `ui.workbench.r75_menu_text_m5_m8_and_ime` (1 check) |
| `R75-NB1-timeout-before-widget` | CAUGHT | `ui.workbench.r75_repeat_widgets_and_nb1` (1 check) |

### 第 075 轮本机验证（Windows Clang 21）

- `lnv_ui_tests ui.workbench. ui.events ui.core ui.widgets. ui.pro.`：`162 tests, 0 failed`（`4096` 命令 500 次按键派发 `1.17 ms`）；
- `lnv_fuzz_keymap_json_replay tests/fuzz/corpus/keymap_json`：`replayed 4 inputs`，exit 0；
- `lnv_header_cpp`、`lnv_all_cpp_unity`：构建通过；
- `tools/checks/check_abi.py --check`：`719 baseline functions, 1071 baseline constants, 319 experimental types`，exit 0；
- `tools/checks/check_repo.py`（带 `LNV_DXC` 与 `LNV_SPIRV_CROSS`）：`Repository checks passed.`，exit 0；
- `tools/amalgamate/amalgamate.py --profile full --check-reproducible`：`two runs are identical (2519 files)`，exit 0。
- 未在本机验证：macOS、iOS、Android、Metal、GLES3、TSan、共享库导出（交由 CI 覆盖）。
