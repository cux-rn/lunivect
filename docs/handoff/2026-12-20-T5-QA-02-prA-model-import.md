# 2026-12-20 T5-QA-02 PR A：`Ext::ModelImport` 内存安全与 Fuzz 增强

分支：`neon/T5-QA-02-model-import-mem-safety`（基于 `cab10c458`）
状态：implemented (untested on macOS / Android)

## 变更范围与修复摘要

- **`32#1` / `KI-187` (`src/ext/model_import/mi_gltf.c`)**：`cgltf_load_buffers` 之后再次校验稀疏访问器索引上界；动画 `weights` 输出强制校验为 `CGLTF_TYPE_SCALAR` 且元素数精确等于 `keyframes * morph_targets * multiplier`。
- **`32#2` / `KI-188` (`src/ext/model_import/mi_gltf.c`)**：不修改 `third_party/cgltf`，在加载后使用 `lnv_mul_overflow_size` / `lnv_add_overflow_size` 复验全部 `bufferView`、访问器与稀疏视图的 `stride * (count - 1)` 边界。
- **`32#3` / `KI-189` (`src/ext/model_import/mi_gltf.c`)**：动画关键帧总数与载荷分配全部计入内存预算，先按 64 位比较上限再收窄至 32 位；核实说明：`3-short-output.gltf`（“输出比输入短”）未复现，`cgltf_validate` 已拦截该情形。
- **`32#4` / `KI-190` (`src/ext/model_import/mi_gltf.c`)**：校验 `inverseBindMatrices` 类型为 `MAT4` 且元素数 `>= joints_count`。
- **`32#5` / `KI-191` (`src/ext/model_import/mi_gltf.c`)**：为动画 `channels` 单独记录容量，确保释放尺寸与分配尺寸严格一致。
- **`32#6`、`39#3` / `KI-192` (`src/ext/model_import/mi_common.c`)**：`lnv_mi_read_sandbox_file_` 缩容失败或短读时返回错误或保留真实分配容量，消除释放尺寸不匹配。
- **稀疏访问器统一处理**：网格、蒙皮与动画通道均完整支持稀疏访问器读取（失败/越界返回错误）并检查全部 `cgltf_accessor_read_*` 返回值。
- **语料与 Fuzz 增强 (`tests/fuzz/fuzz_gltf.c`、`tests/fuzz/fuzz_obj.c`、`tests/fuzz/corpus/{gltf,obj}/`)**：
  - 将 `gem-poc` 样本（`0-control.gltf`、`1-sparse-write.gltf`、`1b-sparse-vec4.gltf`、`1c-control.gltf`、`2-stride-wrap.gltf`、`4-short-ibm.gltf`、`5-huge-alloc.gltf`）及多文件/稀疏种子（`multifile_tri.bin`、`sparse_pos.gltf`）纳入语料。
  - `fuzz_gltf` 与 `fuzz_obj` 改用 `LnvTrackingAllocator`（校验分配/释放尺寸与内存上限）与内存文件系统，覆盖外部文件、贴图与 MTL 解析器。

## 未改动项

- `KNOWN_ISSUES.md` 与 `HANDOFF.md`：按 `AGENTS.md` 未修改快照文件，已登记 `docs/known-issues/KI-187.md` 至 `KI-192.md`。
- `3-short-output.gltf`：按核实结论未复现（`cgltf_validate` 已要求输出数量等于输入数量 × 分量数 × 倍数）。
- `third_party/cgltf`：未作修改。

## 验证结果

- **`win-msvc-debug` (Windows)**：`lnv_model_import_tests` `8 tests, 0 failed`，`lnv_all_cpp_unity` 通过。
- **`win-clang-debug` (Windows, LLVM 21)**：`lnv_model_import_tests` `8 tests, 0 failed`，`lnv_all_cpp_unity` 通过。
- **`linux-gcc-release` (WSL `Lunivect-CI`)**：`python3 tools/checks/check_repo.py` 通过，`lnv_model_import_tests` `8 tests, 0 failed`，`lnv_all_cpp_unity` 通过。
- **`linux-clang-asan` (WSL `Lunivect-CI`)**：`lnv_model_import_tests` `8 tests, 0 failed`（零泄漏）；`lnv_fuzz_gltf_replay`（10 输入）与 `lnv_fuzz_obj_replay`（3 输入）均通过。
- **本机 30 分钟并行 libFuzzer (WSL `Lunivect-CI`, `LnvTrackingAllocator` + ASan/LSan)**：
  - `fuzz_gltf`：`129,353,167` 次执行 / `1801 s`（`71,822 exec/s`，`cov: 23`, `ft: 69`, `corp: 18/6244b`, `new_units_added: 167`, `peak_rss_mb: 522`），退出码 `0`，零崩溃/零泄漏。
  - `fuzz_obj`：`117,114,021` 次执行 / `1801 s`（`65,027 exec/s`，`cov: 20`, `ft: 91`, `corp: 21/2781b`, `new_units_added: 249`, `peak_rss_mb: 474`），退出码 `0`，零崩溃/零泄漏。

## 未测试项

- 未在 macOS 或 Android 上测试（交由 CI）。
