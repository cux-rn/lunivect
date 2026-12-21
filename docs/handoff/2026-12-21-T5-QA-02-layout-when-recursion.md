# T5-QA-02 — 修复 `layout_runtime` `when_sync_` / `repeat_sync_` 无限递归栈溢出（KI-187）

- 日期：2026-12-21
- 分支：`neon/T5-QA-02-layout-when-recursion`（基于 `origin/main` `3c435d20d`）
- 来源：PR #352 CI run `50702394600` 的 `Fuzz smoke 1/4`（job `156454152606`）命中了与 #352 无关的既有缺陷（`lnv_fuzz_layout_binary` 栈溢出）。

## 根因与修复

- `src/layout/runtime/layout_runtime.c`：
  - `when_sync_` 在 `inst_build_node_` 返回后才更新 `wh->when_active`，子控件同时对同一属性建立 `TWO_WAY` 绑定并赋字面量时触发 `dep_model_changed_cb_ -> when_sync_ -> inst_build_node_` 无限递归。
  - `repeat_sync_` 同理存在重入风险（重建期间 `rep->first_child` 正被移入 `desired[]`）。
  - 修复：为 `LnvLayoutInstNode_` 增加 `syncing` 重入锁（`when_sync_` 激活前额外判空 `wh->first_child`），并为 `LnvLayoutInstance` 增加 `reactive_depth` 上限（`LNVL_MAX_REACTIVE_DEPTH = 32u`）防止跨节点互相触发成环。
- 回归种子与测试：
  - `tests/fuzz/corpus/layout_binary/when_sync_recursion_crash.bin`（1472 B，SHA-256 `be381973bc9193db7cf44b6203b2da71ac7e84907687661a3905f856e945737b`）
  - `tests/layout/test_layout_runtime.c`：`layout.runtime.fuzz_when_sync_recursion_guard`
  - `docs/known-issues/KI-187.md`

## 验证

- 修复前：`win-msvc-debug` 运行 `lnv_layout_runtime_tests layout.runtime.fuzz_when_sync_recursion_guard` 复现 `EXIT=-1073741571`（`STATUS_STACK_OVERFLOW`）。
- 修复后：
  - `win-msvc-debug`：`lnv_layout_runtime_tests layout.runtime.` 14/14 通过。
  - `win-clang-debug`：`lnv_layout_runtime_tests layout.runtime.` 14/14 通过。
  - WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_layout_runtime_tests layout.runtime.` 14/14 通过。
  - WSL `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`layout.runtime.fuzz_when_sync_recursion_guard` 在 `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` 下 1/1 通过（0 泄漏）；整包 14/14 全部 `[ ok ]`（未设置 `LD_PRELOAD=libvulkan_lvp.so` 时退出报 2×56 B `<unknown module>` 驱动线程初始化泄漏）。
  - `tools/known_issues.py check`：243 entries 通过。
