# 决定记录（docs/decisions/）

自 **2026-12-23** 起，新决定按单条文件存放在本目录，不再向根目录 `DECISIONS.md` 追加条目，以避免并发 PR 在同一文件末尾产生合并冲突。

历史决定（2026-12-01 至 2026-12-22）保留在根目录 [DECISIONS.md](../../DECISIONS.md)，不再追加新条目。

## 命名与格式

- **文件名**：`<YYYY-MM-DD>-<task-id>-<short-name>.md`（ASCII 字母、数字、`-`、`_`、`.`），例如：
  - `2026-12-23-T5-OPUS-I-image-provider.md`
  - `2026-12-23-RFC-0035-accepted.md`
- **首行格式**（与 `DECISIONS.md` 历史格式一致）：
  - `<YYYY-MM-DD> · <谁>：<决定摘要>`（亦兼容可选前缀 `- ` 或分隔符 `·`）
  - 示例：`2026-12-23 · Claude（架构）：**RFC-0035 Accepted**（PR #420）：...`
- **正文**：可按需补充背景、定案要点、影响的 RFC/ADR/任务和 PR 链接；使用 UTF-8 无 BOM 与 LF 行尾。

`tools/checks/check_repo.py`（检查 19）会自动校验：
1. 本目录下除 `README.md` 外的每个 `.md` 文件名与首行格式；
2. 根目录 `DECISIONS.md` 未新增日期不早于 `2026-12-23` 的决定条目。
