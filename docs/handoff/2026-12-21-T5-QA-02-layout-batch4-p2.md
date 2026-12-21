# 2026-12-21 T5-QA-02 — Layout 运行时第二批（44-J、N–W）

分支：`neon/T5-QA-02-layout-batch4-p2-v2`（基于最新 `origin/main`，已含 PR `#373` 对 `44-G` / `KI-1065` 的定案修复 `KI-1011.md`；去掉了重复的 `KI-1065.md` 与 `0b66f83b7`）。同时在 `TASKS.md` 登记 PR `#384` 合并评论中的后续体积/性能任务（`T5-PERF-03`–`05`）。

## 修复范围

| 来源 | KI | 文件 | 修复摘要 |
| :--- | :--- | :--- | :--- |
| `44-J` | `KI-1058` | `src/layout/runtime/layout_runtime.c`、`layout_doc.c`、`layout_internal.h` | `LnvLayoutParamFrame_` 增加每参数独立的 `stops`/`tracks` 缓冲避免覆盖；通过 `lnv_layout_schema_lookup_enum_` 解析组件枚举/标志参数 |
| `44-N` | `KI-1059` | `src/layout/runtime/layout_runtime.c` | 内联样式构建时若 `in->parent == NULL` 则取 `lnv_node_parent(inst->ui, in->ui_node)` 的有效主题 |
| `44-O` | `KI-1060` | `src/layout/runtime/layout_doc.c`、`layout_runtime.c`、`layout_internal.h` | 新增 `lnv_layout_f32_to_i32_checked_`，并修复 `twoway_convert_cb_`、`tr()` 与 `Repeat` 计数的浮点转换范围检查 |
| `44-P` | `KI-1061` | `src/layout/binary/lnvl_binary.c`、`src/layout/runtime/layout_vm.c` | 解码器补 `IMAGE` `res://`、`BRUSH` `p0`/`p1` 有限值与色标非递减、`TRACKS` `min_size`/`max_size` 有限值、`STYL` 贝塞尔有限值检查；VM `LNV_VALUE_LENGTH` 补有限值检查 |
| `44-Q` | `KI-1062` | `src/layout/runtime/layout_runtime.c` | `sync_queue_drain_` 记录并回调错误；`when_sync_`、`repeat_sync_`、`inst_build_repeat_node_` 回调后复查销毁标记；`lnv_layout_instance_destroy` 补属主线程校验 |
| `44-R` | `KI-1063` | `src/layout/runtime/layout_vm.c` | `resolve_runtime_path_` 溢出返回 `NULL` 并报 `LNV_ERR_LIMIT_EXCEEDED`；`LNVL_OP_INDEX_GET` 校验动态路径字符集 |
| `44-T` | `KI-1064` | `src/layout/runtime/layout_runtime.c` | `inst_patch_node_` 跳过游离 `LNVL_SNODE_SLOT` 子节点，且 `old_in->param_frames != NULL` 时不再原地复用 |
| `44-U` | `KI-1011`（原 `KI-1065`） | `include/lunivect/layout.h` | 补齐 `instantiate` / `set_model` / `apply_patch` 的 `@return` 错误码（语义冲突已由 PR `#373` 合并进 `origin/main` 并在 `KI-1011.md` 结案，故本分支不再重复新增 `KI-1065.md`） |
| `44-V` | `KI-1066` | `src/layout/runtime/layout_doc.c` | 主题 token 与样式 setter 的枚举/标志查找失败统一返回 `LNV_ERR_NOT_FOUND` |
| `44-W` | `KI-1067` | `src/layout/runtime/layout_vm.c`、`src/layout/binary/lnvl_binary.c` | `bytes()` 超大值改用 `lnvl_bind_format_double`；VM `LNV_VALUE_DURATION` 拒绝负数；`.lnvlb` 编码器区分 `too_large` 并提前返回 `LNV_ERR_LIMIT_EXCEEDED` |

## 待架构师确认

- 无（`KI-1065` 已随 PR `#373` 在 `origin/main` `KI-1011.md` 结案）。

## 验证状态

- `win-msvc-debug`：`layout.runtime.*` 41/41、`layout.sema.*` 12/12、`layout.syntax.*` 13/13、`lnv_fuzz_layout_binary_replay` 958 条输入通过。
- `win-clang-debug`（`-Werror` + `lnv_all_cpp_unity`）：`layout.runtime.*` 41/41 通过。
- WSL `linux-gcc-release`：`layout.runtime.*` 41/41、`layout.sema.*` 12/12、`layout.syntax.*` 13/13、`lnv_fuzz_layout_binary_replay` 958 条输入通过。
- WSL `linux-clang-asan`（ASan+LSan+UBSan `-Werror`）：`layout.runtime.*` 41/41（0 ASan/UBSan 错误、0 Lunivect 泄漏；仅已知 112 B `2x56 B` `<unknown module>` Mesa llvmpipe 泄漏）。
- `python tools/known_issues.py check`：271 条通过。
