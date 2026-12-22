# 2026-12-22 — docs: 拆分 DECISIONS.md 为单条文件

## 变更范围

- 新增 `docs/decisions/README.md`：约定自 2026-12-23 起新决定按 `<YYYY-MM-DD>-<task-id>-<short-name>.md` 单独存放，首行保留 `<YYYY-MM-DD> · <谁>：<决定>` 格式。
- `DECISIONS.md`：历史 123 条决定原封不动，仅在末尾追加一行指向 `docs/decisions/` 的引用说明（不匹配条目正则）。
- 同步说明：`AGENTS.md`、`CONTRIBUTING.md`、`docs/README.md`、`README.md`。
- `tools/checks/check_repo.py`（检查 19）：校验 `docs/decisions/*.md`（除 `README.md` 外）的文件名和首行格式，并禁止向 `DECISIONS.md` 新增超过冻结基线（123 条）的决定条目。
- `tools/checks/test_check_repo.py`：`test_decisions_split_rule` 覆盖合法文件/说明、非法文件名、非法首行和超限追加四种情形。

## 验证证据

- `python tools/checks/test_check_repo.py`：`Ran 50 tests in 9.100s — OK`（含 `test_decisions_split_rule`）。
- `python tools/checks/check_repo.py`（配 `LNV_DXC` 与 `LNV_SPIRV_CROSS`）：`Repository checks passed.`（exit 0）。

## 合并顺序提醒

- 冻结基线 `FROZEN_DECISIONS_COUNT = 123` 基于 `origin/main`（`d2c1d8953`）。若 `#407` / `#410` 等已向 `DECISIONS.md` 追加条目的在途 PR 在本 PR 之前合入，请在合并后按需要更新 `FROZEN_DECISIONS_COUNT` 或将其新增条目迁至 `docs/decisions/`。
