# 2026-12-27 · Neon · 界面核心审查问题修复（第 10 批：KI-1257–KI-1267）

分支：`neon/scan-fixes-7`（基于 `origin/main` `c6e5b591a`）。状态：`implemented (untested on macOS/Android/iOS)`，Windows Debug、Linux Clang ASan+UBSan+LSan 与 Linux GCC Release 均全绿。

## 改动汇总

- **KI-1257**（高，UAF）：`src/ui/ui_theme.c` 在 `lnv_uistyle_reconcile_` / `lnv_uistyle_reconcile_root_` / `lnv_uistyle_reconcile_node_ext_` 期间抬高 `ui->callback_depth` 并在结束时刷 `lnv_ui_flush_deferred_destroys_`，避免 `lnv_uisem_on_prop_changed_` 等触发延迟销毁提前释放正在借用的主题；同步审查布局、绘制、绑定、语义、拖放并补齐 `src/ui/ui_semantics.c` `lnv_ui_semantic_hit_test` 祖先循环与 `src/ui/ui_binding.c` `lnv_uibind_flush_` 末尾刷新。用例：`ui.style.theme_swap_during_reconcile_with_semantics`。
- **KI-1258**：`src/ui/ui_semantics.c` `lnv_uisem_is_idle_` 对已销毁节点丢弃所有待派发语义事件（含 `LIVE_REGION`），同时保留隐藏存活节点的显式 `LIVE_REGION` 播报。用例：`ui.a11y.destroyed_drops_pending_events`。
- **KI-1259**：`src/ui/ui_semantics.c`、`src/ui/ui_internal.h`、`src/ui/ui_custom.c` 统一隐藏子树内聚焦容器只露出自身、不露出子节点；`lnv_ui_semantic_parent` / `lnv_uisem_nearest_nontransparent_` / `lnv_uisem_notify_structure_` / `lnv_uisem_notify_parts_structure_` 保持父子双向对称，并在随机树用例 `ui.a11y.hidden_any` 中增加 `parent`/`children` 互为父子不变量检查。用例：`ui.a11y.hidden_subtree_focused_container`、`ui.a11y.hidden_any`。
- **KI-1267**：`src/ui/ui_semantics.c` 三个文本语义接口（`lnv_ui_semantic_text_unit_range` / `rects` / `hit_test`）改用 `lnv_uisem_class_`，在派生类 `init` 完成前不再调用其回调。用例：`ui.a11y.text_semantics_not_before_init`。
- **KI-1260**：`src/ui/ui_anim.c` 提取 `lnv_uianim_finish_recycled_`，在 `on_complete` / `on_cancel` 回调重入取消、跳转或立即结束后回收 UI 槽位、效果列表与无主驱动记录。用例：`ui.anim.recycled_callback_reentry_no_leak`。
- **KI-1261**：`src/ui/ui_anim.c` 修复 `FILL_FORWARDS` 完成后被替换时保留调用方句柄为 `FINISHED` 并递减 `active_anim_count`，以及无句柄 `FILL_FORWARDS` 保持终值期间继续作为显式动画阻止样式过渡覆盖。用例：`ui.anim.fill_forwards_replace_and_transitions`。
- **KI-1262**：`src/app/app.c` `lnv_app_destroy` 释放 `app->date_language`，并核对 `LnvApp` 其余自有堆字段在创建失败回滚与正常销毁两条路径上全部释放。用例：`conformance.app.date_language_destroy_no_leak`。
- **KI-1263**：`src/ui/ui_events.c` `lnv_uiev_update_hover_` 在每次 `POINTER_LEAVE`/`POINTER_ENTER` 回调后检测 `ui->hovered_node` 变化并及时停止，仅对当前悬停链上节点置位 `HOVER`，并以最新 `ui->hovered_node` 同步光标与悬停提示。用例：`ui.events.hover_callback_detaches_or_moves_target`。
- **KI-1264**（同时覆盖第 6 批计时器问题）：`src/ui/ui_internal.h`、`src/ui/ui_custom.c`、`src/ui/ui_events.c` 为计时器项增加 `defer` 标记（利用结构体空洞零增大小），派发期间新增或更新的计时器推迟至下一帧，不受 `swap_remove` 影响。用例：`ui.events.timer_reset_and_cancel_waits_for_next_frame`。
- **KI-1265**：`src/ui/ui_internal.h`、`src/ui/ui_tree.c` 在副视口销毁与摘链前先序通知整棵子树 `NODE_DESTROYED`（配合 `LNV_UI_NODE_FLAG_SEM_DESTROYED` 防重复、已置 `TEARDOWN` 阻止回调重挂），保留后代节点销毁前的 `parent_id` 与副视口 ID。用例：`ui.viewports.destroy_subtree_descendant_semantics`。
- **KI-1266**：`src/ui/ui_internal.h`、`src/ui/ui_registry.c`、`src/ui/ui_props.c` 将内置类（从 `Node = 1` 起）及非 `EXTENDS_BASE` 自定义类一并计入总继承深度，超过 64 层拒绝注册并返回 `LNV_ERR_LIMIT_EXCEEDED`；同步将 `ui.custom.too_many_levels` 调整为 `LNV_UI_MAX_CLASS_LEVELS - 2u`（因 `Node` + `Control` 已占 2 层）。用例：`ui.custom.inheritance_depth_limit`、`ui.custom.too_many_levels`。

## 验证摘要

- Windows Debug：`lnv_ui_tests`（`ui.core./style./anim./events./a11y./semantics./viewports./custom.` 201/201，`ui.layout./effects./popup./scroll./touch./reorder./tabs.` 325/325，`ui.widgets./pro.` 366/366，`LNV_TEST_DERIVED=1` 283/283）；`lnv_app_tests`（`conformance.app.date_language*` 2/2）。
- Linux Clang ASan+UBSan+LSan：`lnv_ui_tests`（201/201，`LNV_TEST_DERIVED=1` 283/283）；`lnv_app_tests`（2/2）；0 泄漏、0 内存错误。
- Linux GCC Release：`lnv_ui_tests`（201/201，`LNV_TEST_DERIVED=1` 283/283）；`lnv_app_tests`（2/2）。
- 静态与仓库检查：`gccsyn.sh`（16 个改动 `.c` 文件）、`clangcl-tests.sh`（all clean）、`gccamal.sh`（`rc=0`）、`clangamal.sh`（`render2d`/`full` C17 & C++17 均 `rc=0`）、`check_registered_tests.py`、`check_abi.py --check`、`known_issues.py check --no-table`、`check_repo.py` 全部通过。
- 未在 macOS / Android / iOS 上测试。

## 审查以后的改动（Claude，2026-12-27）

- **KI-1263**：离开时第一个回调就换掉了目标的话，旧链上剩下的节点只清了状态，没有收到 `POINTER_LEAVE`，靠它收起的东西会一直留着。现在每个都收到。这是任务书写得不准（“变了就停”），不是 Neon 理解错。
- **KI-1258**：应用替一个马上要销毁的节点播报的话（“已删除这一行”）会被丢掉。现在由它所在窗口的根节点播报，桥接仍然见不到已销毁的节点。任务书原来写的是“`LIVE_REGION` 也算”。
- 两条旧用例写死了旧做法，已跟着改：`ui.kit.timers`（同时到期的两个计时器谁先谁后，没有承诺过）、`ui.area.extends_without_a_flag`（`levels` 现在把内置的类也算进去）。第 10 批的报告里没有跑 `ui.kit.` 和 `ui.area.` 这两组。
- 另登记 KI-2231（测试在真显卡的 GLES3 上差 1 像素，不是这一批引起的）。
