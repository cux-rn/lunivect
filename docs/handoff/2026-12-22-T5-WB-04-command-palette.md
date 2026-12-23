# 2026-12-22 · T5-WB-04 `CommandPalette`（RFC-0028 §5）

- 分支：`neon/T5-WB-04-command-palette`（基于 `neon/T5-WB-03-toolbar-statusbar` `6b9566deb`，仅推分支，不开 PR）
- 状态：`done (local Win Clang 21)`；未在 Linux/macOS/Android、WSL ASan/TSan 或 Metal/Vulkan 上测试

## RFC-0028 §5 要求清单与测试映射

| 编号 | 要求（RFC-0028 §5 / §11） | 实现要点 | 对应测试 |
| :--- | :--- | :--- | :--- |
| CP-01 | `lnv_command_palette_open` 捕获打开前焦点 `previous_focus` 并以顶部居中可轻关弹层打开于目标视口 | `LNV_POPUP_MODAL \| LNV_POPUP_LIGHT_DISMISS \| LNV_POPUP_SCRIM`，`LNV_POPUP_CENTER`，记录 `previous_focus`；重复打开返回 `LNV_ERR_PRECONDITION` | `ui.workbench.cp_focus_scope_keyboard_and_a11y` |
| CP-02 | 打开期间内置命令提供方一律按 `previous_focus` 作用域链解析可用命令与启用态 | 按 `previous_focus` → 祖先 → `{0}` 收集命令并由内层作用域遮蔽同名外层命令 | `ui.workbench.cp_focus_scope_keyboard_and_a11y` |
| CP-03 | 执行选中命令前先关闭弹层并归还焦点至 `previous_focus`，再派发命令；禁用项显示变暗且回车忽略 | 关闭 → 恢复焦点 → `lnv_ui_command_execute`（在 `execute` 回调内断言 `lnv_ui_focused == tf`）；禁用项回车忽略 | `ui.workbench.cp_focus_scope_keyboard_and_a11y` |
| CP-04 | `lnv_command_palette_close` 关闭弹层、取消活跃 `LnvPaletteQuery` 并归还 `previous_focus`（含 Esc 与外部点击关闭） | `LNV_UI_EVENT_POPUP_CLOSED` 与 `lnv_command_palette_close` 共享取消与焦点归还路径 | `ui.workbench.cp_focus_scope_keyboard_and_a11y`、`ui.workbench.cp_providers_and_async_tokens` |
| CP-05 | 确定性线性扫描 $O(n+m)$ 模糊匹配：同时匹配 `label`、`name`、`category` | `lnv_wcp_fuzzy_match_cmd_`，支持多空格分词与 UTF-8 字节级匹配（无正则回溯） | `ui.workbench.cp_fuzzy_ranking` |
| CP-06 | 排序规则：`label` 命中严格排在仅 `name`/`category` 命中之前；同类内连续 > 词首边界（空格、`.`、`_`、`/`、`-`、`:`、驼峰）> 靠前位置 > 较短候选 > 注册顺序稳定 | `LNV_WCP_LABEL_TIER = 1000000` + `lnv_wcp_cand_better_` | `ui.workbench.cp_fuzzy_ranking` |
| CP-07 | 返回最多 `LNV_PALETTE_MAX_HIGHLIGHT_SPANS = 32u` 组 UTF-8 字节高亮区间并真实绘制高亮 | `lnv_text_layout_selection_rects` 绘制高亮底色胶囊 | `ui.workbench.cp_fuzzy_ranking`、`ui.workbench.cp_snapshots_and_pixels` |
| CP-08 | `LnvPaletteQuery *` 引用计数异步取消令牌（`retain`/`release`/`is_cancelled`/`text`/`max_results` 均 `@thread any-thread`） | `LnvAtomicU32` 引用计数与取消标志 + 不可变查询副本（CRT 堆分配，确保 `LnvUi` 先销毁后工作线程仍无 UAF） | `ui.workbench.cp_providers_and_async_tokens` |
| CP-09 | `query()` 切换/关闭/移除提供方/销毁面板或 `LnvUi` 时旧令牌标 cancelled 并释放面板引用，工作线程安全零 UAF | 真实工作线程并发轮询 `is_cancelled`/`text`/`max_results` 期间主线程销毁 `CommandPalette` 与 `LnvUi`，join 后确认 `saw_cancelled == true` | `ui.workbench.cp_providers_and_async_tokens` |
| CP-10 | `lnv_command_palette_submit_results` 仅 owner-thread，已取消/跨面板/已移除提供方干净丢弃（`LNV_OK`, `*out_accepted = false`），深拷贝且校验上限/flags/reserved | 限 200 项、高亮 ≤ 32、文本 ≤ 512B、`flags`/`reserved0`/`reserved1` == 0，越界高亮区间拒绝 | `ui.workbench.cp_providers_and_async_tokens` |
| CP-11 | 自定义提供方：`add_provider`/`remove_provider`（限 16、前缀 ≤ 16B 唯一、拒绝重复前缀） | 最长前缀匹配并剥离前缀后传入 `LnvPaletteQuery`；更新占位提示 | `ui.workbench.cp_providers_and_async_tokens` |
| CP-12 | 键盘操作：`Up`/`Down`/`Ctrl+Home`/`Ctrl+End`/`PageUp`/`PageDown` 移动选中并滚动跟随，`Return` 执行，`Escape` 关闭并归还焦点 | 以 `LNV_HANDLER_PREVIEW` 注册在 `CommandPalette` 隧道阶段截获，IME 组合态下不抢键 | `ui.workbench.cp_focus_scope_keyboard_and_a11y` |
| CP-13 | 无障碍：角色 `LNV_ROLE_DIALOG`，`accessibleName`，打开及结果数量变化时礼貌播报 | `metadata/widgets/CommandPalette.json`（ID 44）、`lnv_uisem_notify_live_(..., LNV_LIVE_POLITE, ...)` | `ui.workbench.cp_focus_scope_keyboard_and_a11y` |
| CP-14 | 空结果状态真实绘制（加载字体快照与像素断言） | 居中绘制 `"No matching commands"`，已肉眼核对 `wb04_empty_100.png` | `ui.workbench.cp_snapshots_and_pixels` |
| CP-15 | 10,000 条命令性能与长列表渲染（结果截断 ≤ 200 项，记录单次按键匹配耗时） | 有界 top-200 插入维护；**Windows Clang 21 Debug（`-O0`）10,000 条命令 `"save doc"` 5 次中位数：`8.015 ms`** | `ui.workbench.cp_scale_10k_perf` |
| CP-16 | 可见 UI 快照/像素断言（加载合成多脚本 TTF，Dark 100% / Light 200% / 空态） | 软件渲染离屏回读断言非背景像素 > 1/6，已肉眼核对 `wb04_dark_100.png`、`wb04_light_200.png`、`wb04_empty_100.png`（卡片边框、聚焦输入框、搜索图标、高亮胶囊、选中条、分类文本、右侧快捷键、空态文案均正常） | `ui.workbench.cp_snapshots_and_pixels` |

## 验证结果

- Windows Clang 21 Debug：
  - `lnv_ui_tests.exe ui.workbench.`：**`29 tests, 0 failed`**（含既有 `T5-WB-01`、`T5-WB-03` 及新增 5 项 `CommandPalette` 测试）。
  - `python tools/checks/check_abi.py --check`：通过（`719 baseline functions, 1071 baseline constants, 332 experimental types (0 back-references)`）。
- `[cp-bench] 10000 cmds fuzzy scan median: 8.015 ms`（Debug `-O0`，Release 下未测）。
- 未运行：Linux GCC / WSL ASan / WSL TSan（需后续在 CI 上跑 TSan 验证多线程并发令牌）/ macOS / Android / 四后端 Golden（`ui_command_palette`）。

## 备注

- `lnv_node_on` 隧道截获须使用 `LNV_HANDLER_PREVIEW`（非 `LNV_ROUTING_TUNNEL_BUBBLE`），已在自测中定位并修复。
- `LnvPaletteQuery` 使用 CRT `malloc`/`free` 而非 `ui->alloc`，确保工作线程在 `CommandPalette` / `LnvUi`（含 `LnvTrackingAllocator`）销毁后仍可安全读取与释放令牌，不触发 UAF。
