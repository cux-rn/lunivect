# 交接：T5-QA-02 — 修复 `layout_runtime.c` `when`/`Repeat` 同步重入与跨节点 UAF（KI-299）

- **日期**：2026-12-21
- **任务**：`T5-QA-02`（修复 `#352` CI `Fuzz smoke 1/4` 暴露的 `main` 既有崩溃，落实 `#355` 审查定案 `issuecomment-7899324631`）
- **分支**：`neon/T5-QA-02-layout-when-recursion`
- **状态**：`in progress`（PR #355 待复审合入）

## 审查修正摘要（相对首版 `58a3e259b`）

1. **恢复 `KI-187`，改登记 `KI-299`**：已从 `origin/main` 完整恢复 `docs/known-issues/KI-187.md`（ModelImport glTF 稀疏访问器越界），本问题单独登记为 `docs/known-issues/KI-299.md`（Neon 旧区间 120–299 最后一个编号）。
2. **修前 ASan 复现（按审查要求先证再改）**：
   - 在旧提交 `58a3e259b`（`syncing` + `reactive_depth=32`）上运行新增 4 项测试（`linux-clang-asan`）：
     - `ki299_when_self_deactivate`：FAIL（5 checks，`root/gated` 与 `root/gated/cb` 在 `cond == false` 时仍挂载）；
     - `ki299_repeat_count_reentry`：FAIL（`lnv_node_child_count(ui, root) == 1u (3 vs 1)`，单次通知下 `items.count = 1` 的重入被丢弃）；
     - `ki299_nested_when_uaf_guard`：**ASan `heap-use-after-free`（退出码 `134`）**，读取点 `inst_link_child_` (`layout_runtime.c:272:39`) ← `when_sync_` (`:1379`) ← `dep_model_changed_cb_` (`:609`)，释放点 `inst_node_destroy_` (`:1318`) ← `when_sync_` (`:1385`)；
     - `ki299_cycle_cap_warn`：FAIL（静默截断，未打印含文档名的 `LNV_LOG_WARN`）。
3. **延迟侵入式结构同步队列（替代 `syncing` + `reactive_depth`）**：
   - `src/layout/runtime/layout_internal.h`、`src/layout/runtime/layout_doc.c`：在 `LnvLayoutDoc` 保存 `source_name`（及 `source_name_bytes`），释放时按精确字节归还。
   - `src/layout/runtime/layout_runtime.c`：
     - `LnvLayoutInstNode_` 增加 `sync_queued`、`sync_prev`、`sync_next`（双向侵入式链表，销毁摘除 O(1)）；
     - `LnvLayoutInstance` 增加 `struct_sync_active`、`sync_head`、`sync_tail`；
     - `dep_model_changed_cb_` 收到 `WHEN`/`REPEAT` 时只入队，已在同步中立即返回，否则由最外层驱动 `sync_queue_drain_` 排空（`PROP`/`TR` 回调仍同步执行，其引发的 `WHEN`/`REPEAT` 通知同样入队）；
     - `inst_node_destroy_` 释放前调 `sync_queue_remove_`；
     - `lnv_layout_instantiate`、`lnv_layout_instance_set_model`、`lnv_layout_apply_patch` 均在 `struct_sync_active` 下运行并于退出前排空队列；`lnv_layout_instance_destroy` 清理队列；
     - `sync_queue_drain_` 单次上限 `4096` 步，超限且队非空时记 `LNV_LOG_WARN`（带文档名），剩余节点留在队中。
4. **测试（`tests/layout/test_layout_runtime.c`）**
   - 保留崩溃种子用例 `layout.runtime.fuzz_when_sync_recursion_guard`（`tests/fuzz/corpus/layout_binary/when_sync_recursion_crash.bin`，SHA-256 `be381973bc9193db7cf44b6203b2da71ac7e84907687661a3905f856e945737b`）；
   - 新增 `ki299_when_self_deactivate`、`ki299_repeat_count_reentry`（单通知包装 `LnvModel`）、`ki299_nested_when_uaf_guard`、`ki299_cycle_cap_warn`（纯 `.lnvl` `B`-before-`A` 双向翻转 2-循环）。

## 验证结果（实测）

- `linux-clang-asan`（ASan + UBSan + LSan，`LD_PRELOAD=libvulkan_lvp.so`）：5 项单项全绿且全套 `layout.runtime.` **18/18 通过**，零 UAF、零 UB、零泄漏。
- `win-msvc-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`layout.runtime.` **18/18 通过**。
- `win-clang-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`layout.runtime.` **18/18 通过**。
- WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`layout.runtime.` **18/18 通过**，`lnv_all_cpp_unity` 编译通过。
- `python tools/known_issues.py check`：通过（`244 entries`）。
