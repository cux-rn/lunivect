# 2026-12-10 · Neon · T4-G2D-01 PR 2：`LnvFileSystem::seek`、Core `.lnvpak` 读写器（`core/pak.h`）与 `fuzz_lnvpak`

- 分支：`neon/T4-G2D-01-core-pak-and-seek`（基于并指向 `main`）
- 关联规范：`RFC-0020` §7.0/§7.1（含 `#146` 修订）、`specs/lnvpak-format.md`（v1.0 Normative）
- 状态：`implemented (untested on Linux/macOS/Android)`

## 做了什么

- **Core `LnvFileSystem::seek`（`include/lunivect/core/fs.h`、`src/core/fs.c`）**：
  - 在 `LnvFileSystem` 末尾追加可选 `LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset)`（不支持时为 `NULL`）；
  - 在 `lnv_native_file_system()`（Windows `SetFilePointerEx` / POSIX `lseek`）与 `LnvDirFileSystem` 中实现 `seek`（`offset == size` 合法，`offset > size` 返回 `LNV_ERR_INVALID_ARGUMENT` 且不改变当前游标）。
- **Core `.lnvpak` v1 读取器、打包器与 VFS 适配器（`include/lunivect/core/pak.h`、`include/lunivect/core.h`、`src/core/pak.c`、`src/core/CMakeLists.txt`、`tests/cpp/core_unity.cpp`）**：
  - `lnv_pak_open_fs` / `lnv_pak_open_memory` / `lnv_pak_destroy` / `lnv_pak_entry_count` / `lnv_pak_entry_info` / `lnv_pak_find`（O(log N) 零分配二分）/ `lnv_pak_read_entry`：逐字段小端解析 + 全溢出检查 + 头部/TOC CRC32C 强校验 + 规范 UTF-8 路径校验 + 严格升序校验 + 非空负载 O(N log N) 不重叠校验；支持零拷贝 `fs->map`（≤ 1 GiB）、互斥锁保护的 4 GiB `fs->seek` + `fs->read` 并发流式模式及前向流内存回退；
  - `lnv_pak_as_file_system` 与 `lnv_pak_file_crc_verified`：`open_read` 不预读、顺序读边读边累加 CRC 并在精确 EOF 校验、`seek` 后立即停检并置 `crc_verified = false`、底层已映射/在内存时提供零拷贝 `map` 并校验全条目 CRC（除非指定 `LNV_PAK_SKIP_ENTRY_CRC`），流式模式下 `map`/`unmap` 为 `NULL` 以便 `lnv_fs_view_open` 自动回退拷贝；
  - `LnvPakBuilder`（`create`/`destroy`/`add_bytes`/`write_file`/`write_memory`）：开放寻址表 O(1) 拒绝重复与仅 ASCII 大小写冲突路径，原生流式写文件与自定义分配器内存输出。
- **测试、Fuzz 与生成文档（`tests/unit/test_fs_context.c`、`tests/unit/test_pak.c`、`tests/fuzz/fuzz_lnvpak.c`、`tests/fuzz/corpus/lnvpak/`、`.github/workflows/ci.yml`）**：
  - `core.fs` 新增 `fs.seek`；新增 `core.pak` 6 组测试（含 4 线程并发流式读取、零拷贝 `map`、`seek` 停检、全套畸形输入拒绝与 `LnvTrackingAllocator` 零泄漏断言）；
  - 新增 `fuzz_lnvpak`（原样 + 修复头/TOC CRC 双通深挖 + 零泄漏断言）及 3 个语料种子，并接入 CI 60 s `Fuzz smoke`；
  - 重生成 `docs/api/reference/`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。

## 本机验证（Windows 11 x64）

- `win-clang-debug`（`-Werror`）、`win-msvc-release`（`/W4 /WX`）、`win-msvc-asan`：`lnv_core_cpp_unity`、`lnv_all_cpp_unity` 零警告通过；`core.text`、`core.fs`、`core.pak`、`fuzz.lnvpak.replay` 全绿。
- Linux / macOS / Android、TSan 与 60 s `fuzz_lnvpak` 待 CI。
