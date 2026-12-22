# 2026-12-22 — `KI-1116` 次级视口脏标记在 `lnv_ui_update` 后未清除

- **分支**：`neon/KI-1116-aux-dirty-cap`（基于 `origin/main` `37a3fada7`）
- **状态**：`in progress`（待 CI 与审查；合入后复核 `win-clang-debug` / Linux Xvfb 实测再关闭 `KI-1116`）

## 根因

`src/ui/ui_tree.c` 中次级视口 `ui->viewports[vi].dirty` 在创建（`:2179`、`:2560`）、全局失效（`:888`）和节点标脏（`:82`、`:98`）时置位，但**从未在 `lnv_ui_update` 中清除**；`lnv_ui_needs_frame`（`:863`）只要检测到任一活跃视口 `dirty != 0` 便返回 `true`，导致任何带浮动次级窗口的应用在 `reduced_motion = true` 且空闲时仍持续请求重绘（`KI-1116` 中 500 ms 内 `aux_in_ring=63`）。

## 改动

- `src/ui/ui_tree.c`：
  - Step 4（样式协调）：同时检查并清除活跃次级视口的 `LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE`；
  - Step 5（布局完成后、Step 5b/7 回调前）：同步清除活跃次级视口的 `LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS`。
- `tests/ui/test_ui_viewports.c`：新增回归测试 `ui.viewports.ki1116_viewport_dirty_cleared_after_update`。
- `docs/known-issues/KI-1116.md`：记录本修复 PR 进度（保持 open，待 CI 实测确认）。

## 修复前失败输出（`origin/main` `37a3fada7`）

```text
  FAIL ui.viewports.ki1116_viewport_dirty_cleared_after_update (tests\ui\test_ui_viewports.c:2340): !lnv_ui_needs_frame(ui, &dl)
  FAIL ui.viewports.ki1116_viewport_dirty_cleared_after_update (tests\ui\test_ui_viewports.c:2346): !lnv_ui_needs_frame(ui, &dl)
[FAIL] ui.viewports.ki1116_viewport_dirty_cleared_after_update (2 checks)
```

## 验证

- Windows MSVC Debug（`D:/LnvBuild/neon/ki1116`）：`lnv_ui_tests ui.viewports. ui.core ui.events ui.layout` **61/61 passed**。
- 未在本机运行 `conformance.app.frame_rate_cap_main_capped_aux_uncapped`（Linux Xvfb / `win-clang-debug` 交由 CI 验证）。
