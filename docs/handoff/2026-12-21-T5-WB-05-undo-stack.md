# 2026-12-21 · `T5-WB-05`（部分）：`LnvUndoStack` 文档级撤销栈

- **分支**：`neon/T5-WB-05-undo-stack`
- **依据**：`RFC-0028 §6`（PR `#321`，Accepted）
- **范围**：仅 `Lunivect::Core` 内的 `LnvUndoStack`（`LnvSettings` 与 `TextField`/`TextArea` 空栈防穿透专项测试留后续 PR）；本 PR 同时解除 `T5-EXT-01` `CodeEditor`（`RFC-0023 §12.2`）对 `LnvUndoStack` 的依赖。
- **状态**：`in progress`（等待审查与 CI）

## 改动内容

1. 新增公共头文件 `include/lunivect/core/undo.h`（标注 `@stability experimental`，并入 `include/lunivect/core.h`）。
2. 新增实现 `src/core/undo.c`（接入 `src/core/CMakeLists.txt` 与 `tests/cpp/core_unity.cpp`）：
   - 所有权唯一规则：`lnv_undo_stack_push` 在参数校验、标签长度上限（`<= 256B`）、`memory_bytes <= max_bytes` 及内存预留全部通过后才调用 `redo()`，仅在返回 `LNV_OK` 时接管 `cmd_user`；若 `try_merge` 拒绝且回退扩容失败，对 `EXECUTE` 模式回滚 `undo()` 并保留调用方所有权且不截断重做分支。
   - 合并（coalescing）：需未 `seal_merge`、未跨事务分组边界、未跨 `clean` 标记、非零相同 `merge_id` 且 `vtbl` 一致。
   - 嵌套事务分组（上限 16 层）：`undo`/`redo` 第 `k` 条失败时逆向恢复 `0..k-1`；恢复自身失败或 `abort_group` 撤销失败时执行灾难恢复（清空历史并永久置 `is_clean = false`，触发监听并返回原错误）。
   - 按顶层整组/条目从最旧端淘汰（满足 `max_entries` 与 `max_bytes`）；仅当 `clean_index` 被淘汰或位于被截断重做分支内时置 `-1`（若保存点在被淘汰条目之后且仍可通过撤销剩下条目到达，`clean_index` 随淘汰前移）。
   - 绑定 `LnvContext` 所属线程与分配器，含 `in_callback` 重入拒绝及子对象泄漏计数。
3. 新增单元测试 `tests/unit/test_undo.c`（接入 `tests/CMakeLists.txt`、`tests/unit/test_main.c` 的 `undo` 套件）：
   - `undo.ownership_validation_and_thread_checks`
   - `undo.merge_clean_seal_and_oom_atomicity`
   - `undo.groups_nested_abort_and_partial_failure_recovery`
   - `undo.whole_group_eviction_and_clean_eviction`
4. 重新生成 `docs/api/reference/`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。

## 验证结果

- `python tools/checks/check_abi.py --check`：`ABI check passed: 716 baseline functions, 1017 baseline constants, 251 experimental types (0 back-references).`
- `python tools/checks/check_repo.py`：除本机缺少 DXC 1.9.2609 的 9 个固定着色器生成器外无其他错误（`metagen` 产物已重生成待复核）
- `win-msvc-debug`（Core 独立构建）：`lnv_unit_tests undo.` **4 tests, 0 failed**；`lnv_core_cpp_unity`、`lnv_header_cpp` 通过
- `win-clang-debug`（Core 独立构建）：`lnv_unit_tests undo.` **4 tests, 0 failed**；`lnv_core_cpp_unity`、`lnv_header_cpp` 通过
- WSL `Lunivect-CI`（Core 独立构建，`-DLNV_WARNINGS_AS_ERRORS=ON`）：
  - `linux-gcc-release`（GCC 13.3.0）：`lnv_unit_tests undo.` **4 tests, 0 failed**；`lnv_core_cpp_unity`、`lnv_header_cpp` 通过
  - `linux-clang-asan`（Clang 18.1.3，`-fsanitize=address,undefined`，`detect_leaks=1`）：`lnv_unit_tests undo.` **4 tests, 0 failed**；`lnv_core_cpp_unity`、`lnv_header_cpp` 通过
- 未在 macOS / Android 上测试。
