# 交接：第 2 批 · 文件与设置代码审查修复（KI-1202–KI-1213）

- **日期**：2026-12-27
- **分支**：`neon/scan-fixes-1`（自 `origin/main` `efecfa3bb` 切出；第 3、4 批将继续接在此分支上）
- **状态**：implemented (untested on macOS, Android, iOS)
- **作者**：Neon

本批处理文件与设置模块代码审查报告（`60-files.md`）中的 12 条问题与 3 条待确认项。因第 1 批分支 `neon/KI-batch-combo-date` 尚未合并且已占用 `KI-1200`、`KI-1201`，本批新登记编号自 **`KI-1202`** 起（`KI-1202`–`KI-1213`），避免合并时编号冲突。

## 已修复（10 项）

| KI | 模块 / 摘要 | 新增用例 | 改前失败 / 变异检出 |
|---|---|---|---|
| `KI-1202` | `src/core/settings.c`：导出到非绑定路径时始终合并（即使设了 `LNV_SETTINGS_SAVE_REPLACE`），更新 `include/lunivect/core/settings.h` 注释并重生成 `docs/api/reference/core.md` | `settings.export_merges_after_replace` | 改前失败 3 项；WSL 非 root 变异检出 2 / 3 项 |
| `KI-1203` | `src/core/files_ops.c`：`files_rename_by_steps_` 在 `files_look_(to, &now)` 成功后改用 `&now` 回滚（覆盖全部三条分支） | `files_ops.rename_rollback_newer` | 改前失败 3 项；WSL 非 root 变异检出 3 / 2 项 |
| `KI-1204` | `src/core/settings.c`：共用 `st_posix_open_reg_` 以 `O_RDONLY \| O_NONBLOCK \| O_NOCTTY \| O_CLOEXEC` + `fstat` 拒绝非普通文件（两处打开与 Windows `FILE_TYPE_DISK` 校验同步），管道/设备返回 `LNV_ERR_IO` 且不改名 | `settings.pipes_and_special_files` | 改前失败 7 项（含 4 处 FIFO 阻塞超时与误改名）；WSL 非 root 变异检出 4 / 3 / 10 项 |
| `KI-1205` | `src/core/settings.c`：流式版本探测上限 `LNV_SETTINGS_MAX_JSON_BYTES`、顶层 `version` 读完即停、防护 `depth == UINT32_MAX` 回绕；超限或不清一律返回 `LNV_ERR_IO` 不改名不覆盖 | `settings.probe_bounded_and_depth_guard` | 改前失败 16 项；WSL 非 root 变异检出 12 / 12 / 1 项 |
| `KI-1206` | `src/core/files_tree.c`：Windows `files_tree_delete_in_` 遇 `ERROR_DIR_NOT_EMPTY && !folder` 时用同名重新以 `DELETE \| FILE_LIST_DIRECTORY` 打开并先再试删除句柄（防二次替换为联接后误入）再进入 | `files_tree.file_became_folder` | 改前失败 8 项 |
| `KI-1208` | `src/core/files_save.c`：共用 `files_is_real_folder_`（`FileAttributeTagInfo` + `IsReparseTagNameSurrogate`）在 `lnv_file_save_open_` 与 `lnv_file_save_end_` 重试路径中允许替换目录符号链接与联接（不动目标目录与内容），真目录仍返回 `LNV_ERR_ALREADY_EXISTS` | `files_ops.write_replace_dir_links` | 改前失败 9 项 |
| `KI-1209` | `src/core/files_ops.c`：Windows `lnv_fs_make_dir` 先用既有的 `lnv_file_path_write_` 消去 `..` 再逐级向上查找，向下恢复字符从规范化副本取（POSIX 不变） | `files_ops.make_dir_dotdot` | 改前失败 7 项 |
| `KI-1210` | `src/core/settings.c`：重入加载另一层时保存/恢复 `in_load_migrate` 并用栈链表 `StMigrateFrame_` 串接外层迁移键规则，确保内层期间与之后外层规则持续生效且内层销毁 `LnvSettings` 无 UAF/泄漏 | `settings.migrate_reentrant_load` | 改前失败 2 项；WSL 非 root 变异检出 2 / 1 / 1 项 |
| `KI-1211` | `src/core/settings.c`：`lnv_settings_set_string_array` 在分配前先检查 `key`、归属线程与 `destroy_pending`；已通查其余 21 个 `lnv_settings_*` 公开入口无同类问题 | `settings.set_string_array_preconditions` | 改前失败 8 项；WSL 非 root 变异检出 4 / 2 / 2 项 |
| `KI-1212` | `src/core/files_ops.c`：Windows `lnv_fs_disk_space` 在 `GetFinalPathNameByHandleW` 返回 `n >= LNV_OS_PATH_CHARS_` 时直接返回 `LNV_ERR_LIMIT_EXCEEDED` 且不改写输出 | `files_ops.disk_space_long_final` | 改前失败 8 项 |

## 未修复 / 待架构决定（2 项）

- **`KI-1207`**（`open`）：Windows `lnv_fs_copy_file` 对符号链接源的 TOCTOU，按第 2 批任务书仅登记、本批不修。
- **`KI-1213`**（`open`，**待架构师决定**）：流式版本探测对指数与畸形数字的处理。任务书要求“版本号只认不带小数点和指数的整数；完整读进来的小文件里，那样的写法是 `LNV_ERR_INVALID_DATA`”，但与以下两处直接冲突：
  1. `docs/rfc/0028-desktop-workbench-infrastructure.md` §7.1（第 1014 行）明确把小数（如 `2.5`）纳入未来高版本探测，要求返回 `LNV_ERR_UNSUPPORTED` / `newer_version = true`；
  2. `tests/unit/test_settings.c:791-810`（`settings.r74_blockers_and_limits`）直接用小文件 `{"version":2.5,"values":{}}` 断言返回 `LNV_ERR_UNSUPPORTED`、`newer_version && read_only && !corrupt` 及随后 `save_file` 返回 `LNV_ERR_PRECONDITION`。
  按约定已停下未改，待确认是修订 RFC-0028 与既有测试，还是保留小数高版本仅拒绝指数/畸形写法。

## 待确认项核查结果

1. **WSL UNC 符号链接（`lnv_os_resolve_`）**：在 `\\wsl.localhost\Lunivect-CI\tmp\...` 新建临时目录实测，`GetFileAttributesW` 返回 `FILE_ATTRIBUTE_REPARSE_POINT (0x400)`，`FSCTL_GET_REPARSE_POINT` 返回 `ERROR_INVALID_FUNCTION (1)`，随后 `CreateFileW`（无论标准 UNC 还是 `\\?\UNC\...`）均返回 `ERROR_PATH_NOT_FOUND (3)`，因此 `lnv_os_resolve_` 报错返回，不会误报 `LNV_OK` + `*out_is_link = false`。本机无真实 SMB 服务器，未测真实 SMB 共享。未登记 KI。
2. **WSL UNC 根路径（`lnv_fs_disk_space`）**：对 `lnv_os_path_("//wsl.localhost/Lunivect-CI")` 生成的不带尾 `\` 路径 `\\?\UNC\wsl.localhost\Lunivect-CI` 实测 `GetDiskFreeSpaceExW` 返回成功（`err = 0`，数值与带尾 `\` 调用一致）。未测真实 SMB 服务器。未登记 KI。
3. **macOS `0311` 项**：按任务书本批不做。

## 验证记录

- **Windows Debug（默认临时目录）**：`lnv_unit_tests` 全部 28 个套件 **277/277 PASS**；`lnv_fuzz_settings_json_replay` 回放 `tests/fuzz/corpus/settings_json` 4 个语料退出码 0。
- **Windows Debug（系统盘用户临时目录下的独立新建子目录，跑完已完整删除）**：`files_copy.` 16/16、`files_tree.` 22/22 及本批全部新增/修改用例均 PASS；另有 5 个既有非本批用例在系统盘用户临时目录下因 Windows 11 Build 26300 系统盘/长前缀行为失败（`files.windows_special`、`files_ops.write_links`、`files_ops.make_dir`、`files_ops.link_forms`、`settings.through_links`），已用原生 Win32 探针确认均非本批回归。
- **Linux Clang ASan+UBSan+LSan（WSL 非 root 用户 `nobody`）**：27/28 套件 **275/275 PASS** + `lnv_fuzz_settings_json_replay` 4/4 PASS + 仅读样本目录的 `mime.` 套件 **5/5 PASS**（合计 **280/280 PASS**，0 泄漏、0 ASan/UBSan 报错）。
- **静态检查与合并单文件**：`clangcl-tests.sh` 9 个改过的 `.c` 全清；`gccsyn.sh`（5 个单测 `.c`）与严格 GCC `-std=c17 -D_GNU_SOURCE -Werror`（4 个 `src/core/*.c`）均退出码 0；`gccamal.sh` 退出码 0；`clangamal.sh`（C/C++ render2d 与 full 4 项）均退出码 0。
- **仓库检查**：`check_repo.py`、`check_abi.py --check`、`check_registered_tests.py`、`known_issues.py check --no-table` 均通过。
- **未测平台**：macOS、Android、iOS、真实 SMB 服务器。
