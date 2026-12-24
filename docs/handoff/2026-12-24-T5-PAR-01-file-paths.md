# 交接：T5-PAR-01 · 路径字符串与自然排序（RFC-0039 §5，第 2 个 PR）

- **日期**：2026-12-24
- **分支**：`claude/T5-PAR-01-file-paths`，从 `origin/main` 开，不依赖 JSON（`T5-PAR-03`）
- **状态**：in progress（代码、测试与文档写完，待审查和 CI）
- **作者**：Claude

## 现在的样子

- **`include/lunivect/core/file_path.h`**、`src/core/file_path.c`：`lnv_file_path_name/extension/stem/parent/is_absolute`、`append`、`normalize`、`relative`、`to_native`。只算字符串，不碰磁盘。取各部分不分配内存；`normalize`、`relative` 各分配一次。
- **`lnv_str_cmp_natural`**（`text.h`，`src/core/text_natural.c`）：`track 2` 在 `track 10` 前面。
- 两种规则在每个系统上都测：测试把 `file_path.c` 按 Windows 和其他系统的规则各编一次，函数换个名字（`tests/unit/file_path_rules.h`）。库里只有当前系统的那种。
- 现有代码没有改用它。拖放、文件监视、设置存储里各有一小段处理 Windows 路径的代码，归第 3 个 PR（长路径）一起迁移。

## 定下来的边界

RFC 没有说清的 Windows 形式，按“不会悄悄指到别处”定，完整的表在 RFC §5.1，每一行都有测试：

- `\\?\C:\a`、`\\?\UNC\server\share` 就是 `C:/a`、`//server/share`；`\\.\`、`\\?\Volume{…}`、`\??\` 是设备，不是文件路径。
- `//server/share` 是根，没有上一级。`//server`、`//server//share` 不完整，拒绝。后一种 Windows 能打开，但再接 `/../b` 会离开共享（实测）。
- `C:a`、`C:` 和名字里的 `:` 一律拒绝，所以 `./C:/a` 不会化简成 `C:/a`。

## 需要知道的

- `normalize` 只看文字。`..` 前面那一段是链接时，结果可能和系统找到的不是同一个地方。
- `append` 允许 `..`，也不检查保留名。来自文件或网络的名字先过 `lnv_path_normalize`。
- 相对路径比较名字时区分大小写，所以在 Windows 上可能绕一段，但一定对。
- 中文名字按码位排，不按拼音；按语言排序是 `T5-PAR-10`。

