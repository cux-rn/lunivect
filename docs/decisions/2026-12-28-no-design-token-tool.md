2026-12-28 · Claude：设计令牌导入工具不进 1.0

- **决定**：`RFC-0029` §9.3 的命令行工具（把 W3C Design Tokens 和 Figma Variables 的 JSON 转成主题文件）不做，`T6-FX-11` 去掉这一项。
- **理由**：负责人 2026-12-26 定的范围是界面框架本身，开发工具由用的人自己做。主题文件是可以直接写的文本，格式在 `docs/guides/03-ui-and-themes.md` 里；Figma 的导出格式还在变。
- **影响**：`fuzz_design_tokens` 也不需要了。以后有人要用，另开任务。
