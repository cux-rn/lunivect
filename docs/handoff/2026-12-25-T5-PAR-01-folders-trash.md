# 交接：T5-PAR-01 · 常用文件夹与回收站（RFC-0039 §8，第 6、7 个 PR 合成一个）

- **日期**：2026-12-25
- **分支**：`claude/T5-PAR-01-folders-trash`，从 `claude/T5-PAR-01-url-mime`（#489）开
- **状态**：in progress（代码、测试与文档写完，待审查和 CI）；macOS 部分 implemented (untested on macOS)
- **作者**：Claude

## 现在的样子

- **`lunivect/folders.h`**（Platform 模块）只有两个函数：`lnv_folder_path` 给出 12 个文件夹里的一个，`lnv_move_to_trash` 把文件、链接或文件夹移到回收站。
- **`src/platform/folders.c`**：四个系统各写一个 `folder_find_`，公共部分检查参数、接上 `app_id`、化简路径。
- **`src/platform/trash.c`** 拒绝空路径、根目录、`.`、`..`，然后交给 `trash_win32.c`、`trash_linux.c` 或 `trash_macos.c`；Android、iOS 返回 `LNV_ERR_UNSUPPORTED`。
- `app_id` 和单实例共用 `lnv_platform_is_app_id_`（`single_instance.c`）。

## 需要知道的

- **Windows 不用 `IFileOperation`。** 比回收站还大的文件，它会直接删掉，还报成功，事先也不说（RFC §8.2 有探针结果）。`ITransferSource::RecycleItem` 只做“放进回收站”，做不到就返回错误。代价：资源管理器里不能撤销，要从回收站还原。
- 外壳把 `d.`、`d `（空格结尾）当成 `d`。所以先核对外壳找到的文件和我们说的是不是同一个（文件号），不是就返回不支持。
- 用户或管理员关掉了回收站时，外壳会怎样还没有看到，所以先查设置，设了就不试。`platform.trash.off_for_real` 会真的改这项设置，只在 GitHub 的机器上跑；它把系统的反应打印成一行 `NOTE`，第一次 CI 跑完可以据此更新 RFC。
- **Linux**：文件和家目录在同一个卷上就用家里的回收站，它用不了就返回不支持，不去根目录另建一个。别的卷才用卷顶层的 `.Trash/<uid>`、`.Trash-<uid>`。
- 先写 `.trashinfo`，再改名。中途断掉时文件要么在原处，要么在回收站里并且有记录。
- Flatpak、Snap 里返回不支持（KI-2056）：沙箱里的回收站用户看不见。
- `user-dirs.dirs` 没写桌面时是 `$HOME/Desktop`；写成 `$HOME/` 是用户不要这个文件夹，返回 `LNV_ERR_NOT_FOUND`。

### 在自己电脑上跑测试

Windows 的用例用的是真的回收站：每个文件的路径里都有进程号和随机数，跑完按回收站记录里的原路径找到它们，只删那几个，别的项不碰，也不清空。Linux 的用例把 `HOME` 换成临时文件夹。`trash_faults.c` 里有护栏：要改的路径不在本次测试的文件夹里，进程就先结束。

## 测试

- **每一步都失败一次**：Linux 上每个系统调用换 16 种错误，Windows 上每个外壳调用换 15 种；每次都检查文件在原处，或者在回收站里并且有记录。Linux 上还让进程在每个调用之前结束，以及让别人在每个调用之前放进同名的文件。
- **`user-dirs.dirs`**：每条规则一行的表；模糊测试和另写的一份简单实现对照。

合并了 #489 的 `f19baeb6f` 之后的结果：

| | 结果 |
|---|---|
| Windows 11，MSVC Debug | 完整构建；文件夹 6 个、回收站 10 个用例通过（真的回收站，结束后没有留下东西）；全部单元测试 258 个，文件监视 43 个；`tests.registered` 通过 |
| Windows 11，MSVC ASan | 文件夹 6 个、回收站 10 个通过 |
| Linux，Clang ASan+UBSan，没有权限的用户 | 文件夹 8 个、回收站 16 个通过，含真的挂载（别的卷、只读、磁盘满、绑定挂载） |
| Linux，GCC 发布配置；Clang TSan | 同上；TSan 的进程不能建自己的命名空间，挂载那一个跳过 |
| Android 16 真机 | 示例应用里 `CONFIG`、`DATA` 是 `files`，`CACHE`、`TEMP` 是 `cache`，其余 8 个返回不支持；测试程序的 4 个用例通过 |
| 模糊测试 `fuzz_user_dirs` | 两次各 10 分钟，7057 万次和 8574 万次，没有发现问题 |
| 逐处改坏（只在 Linux 的隔离环境） | 108 处，发现 105 处；其余 3 处改了结果一样。Windows 的代码没有这样试过，只让每一步失败一次 |
| 编译 | clang-cl、NDK、GCC 单文件版、C++17（MSVC、Clang、GCC）没有警告 |

没有测：macOS、iOS、Windows 10、32 位系统；真的 Flatpak、Snap 环境（只模拟了它们的标志）；桌面文件管理器里还原（记录的格式和 `gio trash` 写的对照过）。

## 体积（x64，MSVC Release，链接后的代码加只读数据）

| | 预算 | 实测 |
|---|---|---|
| 常用文件夹 | 2.5 KB | 1.4 KB |
| 回收站 | 3 KB | 2.9 KB；还没有用过线程的程序另加 1.6 KB |
| 什么也不用的程序 | 0 | 0 |

## 以后可以做的

- KI-2056：Flatpak、Snap 走桌面门户。
- iOS 的文件夹随 `T7-IOS-01` 验证。
