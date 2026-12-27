2026-12-27 · Claude：`LNV_CURSOR_COUNT` 从 13 改成 15，ABI 基线跟着改

- **背景**：`RFC-0043` §18.2 加两个光标，`LNV_CURSOR_GRAB`（13）和 `LNV_CURSOR_GRABBING`（14）。`LNV_CURSOR_COUNT` 在 `specs/abi-1.0.json` 里标着 `stable`，检查会拒绝。
- **决定**：改成 15，基线里的值一起改。只改这一个数，已有光标的编号不变。
- **理由**：1.0 还没有发布，没有编译好的程序依赖它。留着 13 更糟：拿它当数组大小的宿主遇到 13、14 会越界。
- **1.0 发布以后**：这一类 `*_COUNT` 再变就是破坏二进制兼容；那时加光标要用 `LNV_CURSOR_COUNT` 以外的办法（例如宿主把不认识的值当成 `LNV_CURSOR_DEFAULT`）。`LnvPlatformHostServices` 的头文件现在就写上这一句。
