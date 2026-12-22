# 2026-12-23 — `T5-WB-04` 工作台基础设施 PR 4（`CommandPalette` 第 088 轮审查修订）

- **分支**：`neon/T5-WB-04-command-palette`（PR #430；已合并 `neon/T5-WB-03-toolbar-statusbar` `08fa5a654` → 合并提交 `bd339e349`）
- **审查依据**：`rv430-agent.md`（针对 `f579d3b22`）
- **规范**：`RFC-0028` §5、§10、§11 PR 4
- **状态**：`in progress`（第 088 轮审查修订已完成并推送，待复审与 CI）

## 提交列表

| 提交 | 内容 |
| :--- | :--- |
| `bd339e349` | 合并 `neon/T5-WB-03-toolbar-statusbar`（零冲突） |
| `3b4c7c788` | B1、NB9、NB10：O(n) 作用域遮蔽哈希表、`enumerate` OOM 安全与错误传播、`LnvAtomicU64` 实例 ID |
| `5fb9e4423` | B2–B6：RTL 左对齐、初始查询光标置尾、固定顶边 `max(24, floor(h*0.12))`、左键松手与触摸拖动、面板不可聚焦保持输入框焦点 |
| `8d6404df0` | B7、B8、NB7、NB8、NB11：`open`/`close` 重取节点、`query()` retain/release、`POPUP_CLOSED` 返回 `false`、忽略重复回车、`remove_provider` 标脏 |
| `09a74de33` | B9、NB1、NB2、NB12：按码点连续优先（词首优先）再退回子序列、剥离助记符 `&`、拒绝落在 UTF-8 码点中间的高亮区间 |
| `cabd6b227` | B10、B11、NB4–NB6：虚拟子节点语义与选中焦点通知、按 `item_id` 保留选中 / 按 `score` 稳定排序 / `"Searching…"` / 256B 边界截断、内部命令监听刷新、继承 `ToolBar->previous_focus` 作用域、空前缀 `""` 提供方与内置命令合并（同步更新 `ui_workbench.h` 与 `RFC-0028` §5） |
| `508d2a5ff` | B12：交互/边缘/像素回归测试、清理 `test_workbench_p4.c:610` 硬编码本地路径、新增 `ui_command_palette{,_dark,_rtl}` Golden 场景与 D3D11/D3D12 真实参考图、重新生成 `api_reference` / `metagen` 文档与 schema、更新 `TASKS.md` |

## 阻塞问题（B1–B12，均先写失败测试后修复）

| 编号 | 修复要点 | 验证测试 |
| :--- | :--- | :--- |
| B1 | `lnv_wcp_run_builtin_query_` 改为 O(n) 开放寻址哈希表消除同名作用域遮蔽（原 O(n²)） | `ui.workbench.rv430_b1_4000_cmds_open_type_perf`（Windows Debug 实测：4000 命令打开 `3.18 ms`、输入 `'s'` `3.40 ms`；WSL ASan+UBSan：`8.95 ms` / `9.97 ms`） |
| B2 | `lnv_wcp_draw_` 对 `label_tc` 与 `detail_tc` 设 `tp.align = 3u`，避免 RTL 文字画到面板外 | `ui.workbench.rv430_b2_rtl_labels_visible` + D3D11/D3D12 RTL Golden |
| B3 | `widget_text_field.c` 新增 `lnv_wtf_move_caret_to_end_`（`ui_internal.h`），`lnv_command_palette_open` 设初始查询后调用 | `ui.workbench.rv430_b3_initial_query_caret_at_end` |
| B4 | `src/ui/ui_popup.c` 对 `CommandPalette` 固定顶边为 `anchor_r.y + max(24.0, floor(anchor_r.h * 0.12)) + offset.y`，高度随结果变化时搜索框不动 | `ui.workbench.rv430_b4_fixed_top_edge` |
| B5 | 仅接受 `LNV_BUTTON_LEFT`，按下选中、同行松开执行；捕获指针；触摸移动 > 8 DIP 取消执行改为滚动；`POINTER_CANCEL` 清状态 | `ui.workbench.rv430_b5_pointer_left_release_and_touch_drag` |
| B6 | `metadata/widgets/CommandPalette.json` 与 `src/ui/generated/widget_tables.c` 设为 `"focusable": false`；`src/ui/ui_events.c` `keep_focus` 加入 `LNV_WIDGET_COMMAND_PALETTE` | `ui.workbench.rv430_b6_blank_click_and_tab_keep_input_focus` |
| B7 | `open` / `close` / `execute_selected_` 每次触发回调后用 `lnv_ui_get_node_` 重取节点，已销毁则立即返回 | `ui.workbench.rv430_b7_open_close_destroy_reentrancy` |
| B8 | 调用 `prov->query(prov->user, q)` 前后 `lnv_palette_query_retain` / `lnv_palette_query_release` | `ui.workbench.rv430_b8_query_callback_self_mutation` |
| B9 | 按 UTF-8 码点前进匹配；第 1 遍找连续子串（词首优先），第 2 遍退回码点子序列；连续分数严格高于子序列（同步解决 NB1） | `ui.workbench.rv430_b9_codepoint_and_contiguous_match`、`ui.workbench.cp_fuzzy_ranking` |
| B10 | 补齐虚拟子节点语义回调（`semantic_virtual_children`、`semantic_info` 对 `sub_id == 0` 返回 `LNV_OK`、`semantic_action`、`semantic_focused_sub_id`、`semantic_hit_test_sub_id`）及 `ui_semantics.c` 虚拟焦点转发 | `ui.workbench.rv430_b10_virtual_children_and_focus` |
| B11 | 异步批次按 `item_id` 保留选中（新 `open` 先清空旧会话）；按 `score` 降序稳定插入排序；`!is_final && item_count == 0` 显示 `"Searching…"`；>256B 查询按 UTF-8 码点边界截断 | `ui.workbench.rv430_b11_async_selection_score_searching_utf8_trunc` |
| B12 | 补齐交互/边缘回归（Top-K >200、Up 回绕与滚动入视、PageDown >1 行、滚轮、IME 组合透传、精确点第 0 行、小视口高度钳制、最长前缀、Esc/`remove_provider` 取消查询）与 D3D11 像素元素断言（选中条、图标、高亮、说明、快捷键）；移除 `test_workbench_p4.c:610` 硬编码本地路径（改为 `LNV_WB04_SHOT_DIR`）；新增 `ui_command_palette{,_dark,_rtl}` Golden 场景与 D3D11/D3D12 PNG；更新 `TASKS.md` | `ui.workbench.rv430_b12_interactions_and_edge_cases`、`ui.workbench.rv430_b12_visual_elements`、`golden.d3d1{1,2}.ui_command_palette*` |

## 非阻塞问题（NB1–NB12，除 NB3 外均已修）

- **NB1**：随 B9 连续优先 + 词首加分解决。
- **NB2**：内置命令标签匹配与显示前调用 `lnv_w_strip_mnemonic_`（`rv430_nb2_mnemonic_stripped_and_nb12_span_boundary`）。
- **NB4**：注册内部命令监听器，打开期间命令改名/启用/禁用实时刷新（`rv430_nb4_command_change_refreshes_open_palette`）。
- **NB5**：新增 `lnv_w_tool_bar_effective_scope_`（`widget_tool_bar.c`），从工具栏打开时继承其 `previous_focus` 作用域；`restore_focus_` 失败时回退到 `scope_focus`（`rv430_nb5_open_from_toolbar_inherits_editor_scope`）。
  - 注：该用例仍会打印 2 条 `[error] core: LNV_ERR_PRECONDITION: lnv_node_focus: node is not focusable or interactable`，系测试显式调用 `lnv_node_focus(tb)` 与 `restore_focus_` 尝试还原 `tb` 后回退 `scope_focus` 所致，断言全部通过。
- **NB6**：按定案将空前缀 `""` 提供方定义为“与内置命令合并”，按 `score` 降序稳定排序；已同步 `include/lunivect/ui_workbench.h` 与 `docs/rfc/0028-desktop-workbench-infrastructure.md` §5（`rv430_nb6_empty_prefix_merges_with_builtins`）。
- **NB7**：`LNV_UI_EVENT_POPUP_CLOSED` 返回 `false`，普通订阅也能收到（`rv430_nb7_popup_closed_visible`）。
- **NB8**：忽略 `LNV_KEY_RETURN` 的 `repeat` 按键（`rv430_nb8_repeat_return_ignored`）。
- **NB9**：保存 `alloc_count` 并检查两次 `lnv_ui_command_enumerate` 返回值，`lnv_command_palette_open` 向上传播 `LNV_ERR_OUT_OF_MEMORY`（`rv430_nb9_builtin_query_oom`）。
- **NB10**：`g_wcp_next_instance_id_` 改为 `LnvAtomicU64`。
- **NB11**：`lnv_command_palette_remove_provider` 清空活动提供方结果时标记脏位请求重绘（`rv430_nb11_remove_provider_marks_dirty`）。
- **NB12**：`lnv_wcp_is_utf8_boundary_` 拒绝落在码点中间的提供方高亮区间（`rv430_nb12_reject_mid_codepoint_span`）。

### 按要求未改动项

- **NB3**：Unicode 大小写折叠（`файл`/`öffnen`）。
- **NB13**：`"Type a command..."`、`"No matching commands"`、`"N results"` 等文案 i18n。
- **NB14**：栈上候选数组及关闭时清空保留项。
- **NB15**：每次按键的分配次数优化。

## 本机验证结果

1. **Windows Clang 21.1.0 Debug**：
   - `lnv_ui_tests.exe`：**`290 tests, 0 failed`**（含 `ui.workbench.cp_*` 5 项与 `ui.workbench.rv430_*` 22 项）。
   - `[cp-bench]` 10,000 命令模糊匹配中位数：`7.760 ms`；`[rv430-b1]` 4,000 命令打开：`3.18 ms`、输入 `'s'`：`3.40 ms`。
   - `lnv_header_cpp` 与 `lnv_all_cpp_unity`：编译与链接均通过。
   - Golden：`golden.d3d11.ui_command_palette{,_dark,_rtl}` **`3 tests, 0 failed`**、`golden.d3d12.ui_command_palette{,_dark,_rtl}` **`3 tests, 0 failed`**（全部 **`0 pixels differ by more than 2/255, largest difference 0/255`**）。
   - 6 张 PNG 均已目视检查：顶边固定（`floor(280 * 0.12) = 33 DIP`）、浅/深色对比清晰、助记符 `&` 已剥离、`"Save"` 高亮、禁用项灰化、RTL 下图标/强调条/快捷键正确镜像且无裁切。
     - 注：RTL 图中第 2 行显示为 `...Save As` 系 ASCII 尾部省略号在 RTL 段落下的正常 BiDi 重排；搜索框内 `"save|"` 左对齐系 `TextField` 现有行为（本 PR 未越范围改动 `TextField`）。
2. **静态检查与生成物一致性**：
   - `python tools/docs/api_reference.py --out docs/api/reference`：exit 0。
   - `python tools/metagen/metagen.py --out .`：exit 0（确认此前更新的 `src/ui/generated/widget_tables.c` 与生成器输出逐字节一致）。
   - `python tools/checks/check_abi.py --check`：`ABI check passed: 719 baseline functions, 1071 baseline constants, 357 experimental types (0 back-references).`（exit 0）。
   - `python tools/checks/check_repo.py`（带 `LNV_DXC`、`LNV_SPIRV_CROSS`）：`Repository checks passed.`（exit 0）。
3. **WSL `Lunivect-CI` Clang 18.1.3 ASan+UBSan（`LNV_ENABLE_APP=OFF`，`detect_leaks=0`）**：
   - `lnv_ui_tests --filter ui.workbench`：**`76 tests, 0 failed`**（无 ASan/UBSan 报告；`rv430-b1` 4,000 命令打开 `8.95 ms`、输入 `'s'` `9.97 ms`）。
   - 注：`rv430_b2_rtl_labels_visible` 与 `rv430_b12_visual_elements` 的 D3D11 软件像素检查在 Linux 上因无 D3D11 按设计跳过设备创建。

## 未在本机验证 / 待 CI 产出

- `tests/golden/ref/{vulkan,metal,gles3}/ui_command_palette{,_dark,_rtl}.png`：本机无软件 Vulkan（lavapipe）/Metal/GLES3 环境，禁止跨后端代用；需从对应 CI 制品核对后补入。
- TSan 本轮未在 WSL 单独重跑（`g_wcp_next_instance_id_` 已改为 `LnvAtomicU64`，待 CI 验证）。
- 真实窗口、真实输入法、读屏软件（Narrator/NVDA/VoiceOver）、macOS、Android、共享库导出与 amalgamation 全量构建待 CI 与人工验收。

## 复审之后（Claude）

- 两个测试原来测不出问题，已改：`rv430b_typing_resets_selection_to_top` 只比较命令句柄的低 32 位，各命令的低位相同；搜索框滚动位置的检查只数深色像素，光标本身就够数。去掉各自的修复后，现在都会失败。
- 合并刷新时内存不足，会用错误的大小释放提供方结果的副本。现在把容量一起传下去；测试 `ui.workbench.mixed_refresh_oom` 让第 1 到第 40 次分配依次失败。
- 滚轮改用 `RFC-0037` 的统一换算（合并 main 后漏掉的）：触控板上滚动曾经快 6.8 倍，也不理会系统设置的行数。
- 列表刷新会打断鼠标和手指：`KI-330`，没有修。
- 选中项不跟着后到的结果换，见决定记录第 3 条。
