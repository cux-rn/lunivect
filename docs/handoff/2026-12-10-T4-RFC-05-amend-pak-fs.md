# 2026-12-10 · Neon · T4-RFC-05 修订：`RFC-0020` §7.0/§7.1、`specs/lnvpak-format.md` §6 与 `core/fs.h` `seek` 回调定案

- 分支：`neon/T4-RFC-05-amend-pak-fs-seek`（基于并指向 `main`）
- 关联规范：`RFC-0020`、`specs/lnvpak-format.md`、`include/lunivect/core/fs.h`
- 状态：`in progress`（纯文档 RFC 修订 PR，待 Claude 核对审定后开始 `LnvFileSystem::seek`、`core/pak.h` 与 `Game2D` 实现）

## 做了什么

按 Claude 2026-12-10 对三处 `LnvFileSystem` / `RFC-0020` 冲突的定案，更新 `docs/rfc/0020-game2d-and-lnvpak-api.md`、`specs/lnvpak-format.md` 与 `DECISIONS.md`：

1. **打包器写文件**：删除经由只读 `LnvFileSystem` 写入的 `lnv_pak_builder_write_fs`，改为 `lnv_pak_builder_write_file(builder, native_path)` 与 `lnv_pak_builder_write_memory(builder, allocator, &out_data, &out_size)`；
2. **通用随机访问（方案 B）**：在 `LnvFileSystem` 末尾追加可选回调 `LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset)`（1.0 前 Core 公共结构追加改动，不支持时为 `NULL`），原生文件系统、`LnvDirFileSystem` 与 `lnv_pak_as_file_system(pak)` 均实现 `seek`；pak 句柄一旦 `seek` 即停检 CRC 并置 `crc_verified = false`；pak 文件系统同时实现零拷贝 `map`（底层已映射或在内存时直接返回条目区间指针并校验全条目 CRC，除非设置了 `LNV_PAK_SKIP_ENTRY_CRC`；小资源走 `map`，大视频走 `seek` + `read`）；
3. **常量性**：`lnv_pak_open_fs`、`lnv_pak_as_file_system`、`lnv_g2d_assets_create` 统一使用 `const LnvFileSystem *`（`fs == NULL` 表示原生文件系统），4 GiB 资源包统一走 `fs->seek`，不对原生文件系统做特殊处理。
