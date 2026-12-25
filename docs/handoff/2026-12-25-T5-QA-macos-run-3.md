# 2026-12-25 macOS 完整测试第 3 轮（Claude）

分支 `claude/macos-2026-12-25`。状态：失败的原因都已找到并改好；改过之后在 macOS 上的结果见 PR。

运行 [51613399099](https://github.com/cux-rn/lunivect/actions/runs/51613399099)，提交 `f76fa1572`（比第 2 轮多了 #473 窗口内拖放、#474、#475、#477 JSON 与路径字符串、#478 文件信息与列目录）。Debug 230 项、Release 241 项，各失败 4 项，都不是产品的错误；MSL 编译通过。

- **`golden.metal.ui`、`shared.golden.metal.ui`**：窗口内拖动的三张 Metal 参考图还没有（`ui_drag_line_light_100`、`ui_drag_target_dark_150`、`ui_drag_nowhere_contrast_100`）。人看过画面，和 Vulkan、Direct3D 11 的参考图最多差 2/255，已收作参考图。其余参考图都通过。
- **`core.files`、`amal.core.files`**：只有 `files.random` 失败。macOS 的路径上限是 1024 字节（含结尾的 0），这个测试用 200 个字符的名字和 `x/../` 拼出了更长的路径，`lnv_fs_stat` 如实返回 `LNV_ERR_LIMIT_EXCEEDED`。

## 改动

- `tests/unit/test_files.c`：macOS 上拼出的路径不超过系统的上限。在 Linux 上重现：同样的随机序列，旧写法拼到 1044 字节，新写法最长 841。
- `include/lunivect/core/files.h`、RFC-0039 的限制表：写明 macOS、iOS 只收 1023 字节，路径中间的链接和它后面的部分合起来算。
- `docs/status/feature-matrix.md`：JSON、路径字符串、窗口内拖放在 macOS 上测过了。文件信息那一行由 #479 一起改，等它合并后再更新。

## 说明

“合起来算”这一条来自 XNU 的源码（[`lookup_handle_symlink`](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/vfs/vfs_lookup.c)：目标加上剩下的路径超过 `MAXPATHLEN` 就是 `ENAMETOOLONG`），没有单独在 macOS 上量过。

正在审查的 #479（新建、改名、保存文件）还没有在 macOS 上跑过。它的测试里超过 1024 字节的路径都只在 Linux 或 Windows 上用。
