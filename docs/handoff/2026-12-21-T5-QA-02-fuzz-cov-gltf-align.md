# 2026-12-21 · `T5-QA-02`：恢复 CI 模糊测试库插桩并修复 glTF 未对齐读取

- 分支：`neon/T5-QA-02-fuzz-cov-gltf-align`（基于 PR #339 `neon/T5-QA-02-model-import-rest`）
- 来源：Claude 在 PR #336 评论提出的独立小 PR 要求
- 关联已知问题：`KI-269`（`fixed`）

## 改动摘要

1. **`CMakePresets.json`**：`linux-clang-fuzz` 的 `LNV_SANITIZE` 从 `address;undefined` 改为 `fuzzer-no-link;address;undefined`（`.github/workflows/ci.yml` 无需修改）。
2. **`tools/checks/check_repo.py` + `test_check_repo.py`**：新增检查 16 `check_fuzz_preset`，要求 `linux-clang-fuzz` 的 `LNV_SANITIZE` 必须包含 `fuzzer-no-link`、`address`、`undefined`，并补回归单测。
3. **`src/ext/model_import/mi_gltf.c`**：
   - `mi_gltf_validate_views_and_accessors_` 校验：已加载缓冲区首地址至少 4 字节对齐；普通访问器 `(bv->offset + acc->offset) % comp_sz == 0`、`acc->stride % comp_sz == 0` 且缓冲区按分量对齐；稀疏访问器索引与值的 `(bv->offset + byte_offset)` 及 `acc->stride` 按各自组件大小对齐（溢出安全），不满足返回 `LNV_ERR_INVALID_DATA`。
   - `mi_gltf_decode_cpu_` 对未 4 字节对齐的 GLB 输入指针复制到 16 字节对齐的预算缓冲；`mi_cgltf_alloc_` 注释明确 base64 与外部读入缓冲在 32/64 位上至少 8/16 字节对齐。
4. **测试与种子**：新增 `ext.model_import.gltf_alignment` 与回归种子 `tests/fuzz/corpus/gltf/unaligned_accessor_sparse.bin`。

## 待办与未测说明

- `fuzz-extended.yml` 须在本 PR 合入（或经 CI 确认后）手动触发一次，并将运行 ID 与汇总结果补记至交接记录。
- 本工作树仅在待审 PR 名额空出后推送与开 PR（当前已有 5 个打开 PR，第 6 个名额预留给 PR 3）。
