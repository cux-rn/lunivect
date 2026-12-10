# 2026-12-10 — CI Fuzz 列表补齐与仓库守卫检查

- **任务**：CI 流程补漏（Claude 审查提出）
- **分支**：`neon/ci-fuzz-targets-check`
- **状态**：`implemented (pending CI Fuzz smoke 60 s)`

## 交付内容

1. **补齐 `.github/workflows/ci.yml` 的 libFuzzer 目标列表**：
   - 补入遗漏的 `lnvl_lsp`（`tests/fuzz/fuzz_lnvl_lsp.c`，对应语料 `tests/fuzz/corpus/lnvl_lsp/`）与 `media_subtitle`（`tests/fuzz/fuzz_media_subtitle.c`，对应语料 `tests/fuzz/corpus/media_subtitle/`），覆盖全部 25 个 `tests/fuzz/fuzz_*.c` 目标。
2. **新增仓库守卫规则（`tools/checks/check_repo.py` `check_fuzz_ci` + `tools/checks/test_check_repo.py`）**：
   - 自动校验 `tests/fuzz/fuzz_*.c` 与 `.github/workflows/ci.yml` 中 `for t in ...; do` 列表一一对应（缺失或过期条目均报错），且每个目标具备非空语料目录 `tests/fuzz/corpus/<name>/`。
   - 新增自测 `test_fuzz_ci_completeness` 覆盖缺项、过期项、无语料与全绿四种场景。

## 本地验证

- `python tools/checks/test_check_repo.py`：全部通过；
- `win-clang-debug` / `win-msvc-asan`：`fuzz.lnvl_lsp.replay`、`fuzz.media_subtitle.replay` 通过；
- CI `Fuzz smoke (libFuzzer, 60 s per target)` 将首次对 `lnvl_lsp` 与 `media_subtitle` 执行 60 s libFuzzer 实跑（若暴露崩溃将于本 PR 内一并修复）。
