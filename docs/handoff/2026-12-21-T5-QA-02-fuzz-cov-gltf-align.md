# 2026-12-21 · `T5-QA-02`：恢复 CI 模糊测试库插桩并修复 glTF 未对齐读取

- 分支：`neon/T5-QA-02-fuzz-cov-gltf-align`（基于 PR #339 `neon/T5-QA-02-model-import-rest`）
- 来源：Claude 在 PR #336 评论提出的独立小 PR 要求
- 关联已知问题：`KI-269`（`fixed`）、`KI-287`（`fixed`）

## 改动摘要

1. **`CMakePresets.json`**：`linux-clang-fuzz` 的 `LNV_SANITIZE` 从 `address;undefined` 改为 `fuzzer-no-link;address;undefined`（`.github/workflows/ci.yml` 无需修改）。
2. **`tools/checks/check_repo.py` + `test_check_repo.py`**：新增检查 16 `check_fuzz_preset`，要求 `linux-clang-fuzz` 的 `LNV_SANITIZE` 必须包含 `fuzzer-no-link`、`address`、`undefined`，并补回归单测。
3. **`src/ext/model_import/mi_gltf.c`**：
   - `mi_gltf_validate_views_and_accessors_` 校验：已加载缓冲区首地址至少 4 字节对齐；普通访问器 `(bv->offset + acc->offset) % comp_sz == 0`、`acc->stride % comp_sz == 0` 且缓冲区按分量对齐；稀疏访问器索引与值的 `(bv->offset + byte_offset)` 及 `acc->stride` 按各自组件大小对齐（溢出安全），不满足返回 `LNV_ERR_INVALID_DATA`。
   - `mi_gltf_decode_cpu_` 对未 4 字节对齐的 GLB 输入指针复制到 16 字节对齐的预算缓冲；`mi_cgltf_alloc_` 注释明确 base64 与外部读入缓冲在 32/64 位上至少 8/16 字节对齐。
4. **`src/text/color_glyph.c`（`KI-287`）**：恢复库覆盖插桩后，PR #342 `Fuzz smoke 4/4`（`lnv_fuzz_font`）检出现有语料种子 `tests/fuzz/corpus/font/70d9248eb52565a1b5c7ee413516c5a473a0b212`（4,848 B）在 `size_px=16/32` 下产生 `1000×1000` / `2000×2000` 画布、单种子耗时 11.9 s 触发 5 s 超时。新增 `cg_max_canvas_dim_for_size(desc->size_px)`，将 COLRv1/COLRv0 画布边长上限约束为 `clamp(ceil(8 * size_px), 64, CG_MAX_CANVAS_DIM)`。
5. **测试与种子**：
   - 新增 `ext.model_import.gltf_alignment` 与回归种子 `tests/fuzz/corpus/gltf/unaligned_accessor_sparse.bin`。
   - 新增 `text.color_colrv1_em_canvas_cap`（先红后绿：`0 vs -9` → 通过）。WSL `linux-clang-fuzz` 验证：`text.` **35/35** 通过，`70d9248eb52565a1b5c7ee413516c5a473a0b212` 回放由 `11910 ms` 降至 **`20 ms`**，全量 `tests/fuzz/corpus/font`（907 个种子，`-runs=0 -timeout=5`）`1657 runs in 20 s` 零超时零崩溃。

## 待办与未测说明

- `fuzz-extended.yml` 须在本 PR 合入后手动触发一次，并将运行 ID 与汇总结果补记至交接记录。
