# 2026-12-22 · KI-1118 与 `ui_events.c` 跨事件节点句柄审计

- 分支：`neon/T5-QA-event-invariants`（基于 `origin/main` `5fcba8df2`，仅推分支，不开 PR）
- 状态：`done (local Win Clang 21)`；未在 Linux/macOS/Android 或 WSL ASan/TSan 上测试

## `ui_events.c` 跨事件 `LnvNode` 句柄完整审计表

| 句柄字段 | 所在结构 | 在哪里设 | 在哪里清 | 节点销毁时谁负责 | 本次审计结论与处理 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `popup_dismiss_anchor` | `LnvUi` | `lnv_uipop_on_pointer_down_` (`ui_popup.c:326`) | `LNV_EVENT_POINTER_DOWN` 入口与出口 (`ui_events.c`) | 原先**缺失**；现由 `lnv_uiev_on_node_destroy_` 清零 | **缺陷 `KI-1118`**：原 3 处早退 `break;` 跳过清零。已将 `LNV_EVENT_POINTER_DOWN` 主体包入 `do { ... } while (0);` 并在单一出口统一清零，销毁时同步清零 |
| `pointers[i].capture_node` | `LnvUiPointerTrack_` | `LNV_EVENT_POINTER_DOWN` / `lnv_node_capture_pointer` | `lnv_uiev_clear_pointer_` / `POINTER_UP` / `POINTER_CANCEL` / `WINDOW_FOCUS_LOST` / `lnv_ui_release_pointer` / 视口销毁 | `lnv_uiev_on_node_destroy_` | 完整；本次改为调用 `lnv_uiev_clear_pointer_` 统一清理 |
| `pointers[i].pressed_node` | `LnvUiPointerTrack_` | `LNV_EVENT_POINTER_DOWN` | `lnv_uiev_clear_pointer_`（同时清除祖先 `LNV_STATE_PRESSED`） | `lnv_uiev_on_node_destroy_` | **缺陷**：原销毁分支直接 `memset` 未调用 `lnv_uiev_clear_pointer_`，可能残留祖先 `LNV_STATE_PRESSED`；已改为调用 `lnv_uiev_clear_pointer_` |
| `hovered_node`（及悬停链） | `LnvUi` | `lnv_uiev_update_hover_` (`ui_events.c:720`) | `lnv_uiev_update_hover_`（按深到浅逐层派发 `LEAVE` 并清 `LNV_STATE_HOVER`）/ `WINDOW_FOCUS_LOST` / 视口分离与销毁 | `lnv_uiev_on_node_destroy_` 清零 `hovered_node` | 已覆盖（若后续无鼠标移动，销毁节点时祖先上的 `LNV_STATE_HOVER` 仍留至下次 `update_hover_`，未在此改动以免破坏悬停语义） |
| `focused_node` | `LnvUi` | `lnv_node_focus` | `lnv_node_focus(..., {0})` / 视口销毁与分离 | `lnv_uiev_on_node_destroy_`（并递增 `ime_session_gen`、`focus_edit_version`） | 完整 |
| `main_last_focused` / `viewports[i].last_focused` | `LnvUi` / `LnvUiViewport_` | `lnv_ui_viewport_record_focus_` / 切视口 (`ui_tree.c:1990,1993,2707,2710`) | 切视口恢复时校验 | 原先**缺失**；现由 `lnv_uiev_on_node_destroy_` 清零 | **缺陷**：销毁节点后仍保留悬空句柄；已补齐清理并加入不变量断言 |
| `main_ime_node` / `viewports[i].ime_node` | `LnvUi` / `LnvUiViewport_` | `lnv_ui_viewport_set_ime_state_` / `lnv_node_focus` | `lnv_node_focus` 失焦 / 关闭 IME | `lnv_uiev_on_node_destroy_`（同步清 `ime_wanted`） | 完整 |
| `ime_scroll_node` | `LnvUi` | `ui_layout.c:2199,2223` | `ui_layout.c` 下次重算 IME 避让时 | 原先**缺失**；现由 `lnv_uiev_on_node_destroy_` 清零（同步归零 `ime_scroll_pad_bottom`） | **缺陷**：销毁节点后仍保留悬空句柄；已补齐清理并加入不变量断言 |
| `tooltip_target` | `LnvUi` | `lnv_uiev_update_tooltip_for_hover_` | `lnv_uiev_hide_tooltip_` | `lnv_uiev_on_node_destroy_` 调用 `lnv_uiev_hide_tooltip_` | 完整 |
| `tooltip_node` | `LnvUi` | 懒创建 Tooltip 弹出层 | `lnv_ui_destroy` | `lnv_uiev_on_node_destroy_`（同步置 `tooltip_open = false`） | 完整 |
| `popups[i].content` / `popups[i].anchor` | `LnvUiPopupEntry_` | `lnv_uipop_open_custom_` | `lnv_ui_close_popup` / `lnv_uipop_close_for_viewport_` | `lnv_uipop_on_node_destroy_`（移出弹层或将 `anchor` 清零并标脏） | 完整 |
| 拖拽源（`pointers[i].dragging`） | `LnvUiPointerTrack_` | `LNV_EVENT_POINTER_MOVE` 超阈值 | `lnv_uiev_clear_pointer_`（`UP` / `CANCEL` / `FOCUS_LOST` / 销毁） | 无独立节点字段，复用 `capture_node` / `pressed_node` | 完整 |
| 手势目标（长按/双击） | `LnvUiPointerTrack_` | `LNV_EVENT_POINTER_DOWN` | `lnv_uiev_clear_pointer_` | 复用 `capture_node` / `pressed_node` | 完整 |

## 不变量测试结果

- `tests/ui/test_ui_event_invariants.c` 新增断言：`popup_dismiss_anchor.id == 0`、`main_last_focused`、`viewports[i].last_focused`、`ime_scroll_node`、`pointers[i].pressed_node` 存活且未激活槽位全零。
- 运行 9 组固定种子（原失败种子 `0xC0FFEE5EED123456ULL` + 额外 8 组，共 9 × 1,000 步 + 嵌套弹层 300 步）：
  - `lnv_ui_tests.exe ui.invariants.`：**`2 tests, 0 failed`**（`elapsed=1.50s rc=0`）。
  - `lnv_ui_tests.exe ui.events. ui.popup.`：**`15 tests, 0 failed`**。
  - （说明：首次 9 种子运行时收尾 `POINTER_CANCEL` 阶段因自身随机回调在 `POINTER_CANCEL` 内调用 `lnv_node_capture_pointer` 重新捕获指针导致末尾断言 `!active` 失败，已将收尾验证前设为 `env.cb_budget = 0u` 后重跑全绿；未改产品代码该行为。）
- 未运行：Linux GCC / WSL ASan / TSan / macOS / Android。
